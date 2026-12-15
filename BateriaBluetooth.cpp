#define WIN32_LEAN_AND_MEAN
#pragma comment(linker, "/manifestdependency:\"type='win32' name='Microsoft.Windows.Common-Controls' version='6.0.0.0' processorArchitecture='*' publicKeyToken='6595b64144ccf1df' language='*'\"")
#include <windows.h>
#include <objbase.h>
#include <dwmapi.h>
#include <commctrl.h>
#pragma comment(lib, "dwmapi.lib")
#pragma comment(lib, "comctl32.lib")
#include <shellapi.h>
#include <winrt/Windows.Devices.Bluetooth.h>
#include <winrt/Windows.Devices.Enumeration.h>
#include <winrt/Windows.Devices.HumanInterfaceDevice.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.Storage.Streams.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cwctype>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <vector>

using namespace winrt;
using namespace Windows::Devices::Bluetooth;
using namespace Windows::Devices::Enumeration;
using namespace Windows::Devices::HumanInterfaceDevice;
using namespace Windows::Foundation;
using namespace Windows::Storage;
using namespace Windows::Storage::Streams;
using namespace std::chrono_literals;

namespace
{
constexpr wchar_t levelKey[] = L"System.Devices.BatteryLife";
constexpr wchar_t rawKey[] = L"{104EA319-6EE2-4701-BD47-8DDBF425BBE5} 2";
constexpr wchar_t containerKey[] = L"System.Devices.ContainerId";
constexpr wchar_t endpointKey[] = L"System.Devices.Aep.ContainerId";
constexpr wchar_t addressKey[] = L"System.Devices.Aep.DeviceAddress";
constexpr wchar_t connectedKey[] = L"System.Devices.Aep.IsConnected";
constexpr wchar_t noDevices[] = L"Sin dispositivos inalámbricos detectados";
constexpr wchar_t windowClass[] = L"BateriaBluetooth-D788ADB4";
constexpr wchar_t showMenuName[] = L"BateriaBluetooth.ShowMenu-D788ADB4";
constexpr UINT trayMessage = WM_APP + 1;
constexpr UINT resultMessage = WM_APP + 2;
constexpr UINT devicesChangedMessage = WM_APP + 3;
constexpr UINT preferencesCommand = 1005;
constexpr UINT elapsedControl = 1006;
constexpr UINT_PTR elapsedTimer = 4;
constexpr UINT refreshCommand = 1;
constexpr UINT exitCommand = 2;
constexpr UINT startupCommand = 1004;
constexpr wchar_t runKey[] = LR"(Software\Microsoft\Windows\CurrentVersion\Run)";
constexpr wchar_t runName[] = L"BateriaBluetooth-D788ADB4";

std::wstring StartupCommandLine()
{
    wchar_t path[MAX_PATH]{};
    DWORD length = GetModuleFileNameW(nullptr, path, ARRAYSIZE(path));
    if (!length || length >= ARRAYSIZE(path)) return {};
    return L"\"" + std::wstring(path) + L"\" --inicio";
}

bool StartupEnabled()
{
    wchar_t data[512]{};
    DWORD size = sizeof(data);
    return RegGetValueW(HKEY_CURRENT_USER, runKey, runName, RRF_RT_REG_SZ, nullptr, data, &size) == ERROR_SUCCESS
        && data[0] && _wcsicmp(data, StartupCommandLine().c_str()) == 0;
}

LSTATUS SetStartup(bool enable)
{
    if (!enable)
    {
        if (!StartupEnabled()) return ERROR_SUCCESS;
        return RegDeleteKeyValueW(HKEY_CURRENT_USER, runKey, runName);
    }
    auto command = StartupCommandLine();
    if (command.empty() || command.size() >= 260) return ERROR_FILENAME_EXCED_RANGE;
    return RegSetKeyValueW(HKEY_CURRENT_USER, runKey, runName, REG_SZ, command.c_str(),
        static_cast<DWORD>((command.size() + 1) * sizeof(wchar_t)));
}

constexpr uint8_t headsetBatteryCommand = 0x06;
constexpr uint8_t headsetChargingCommand = 0x48;

enum class Charging
{
    Unsupported,
    Unknown,
    OnBattery,
    Charging,
    Full
};

wchar_t const* ChargingText(Charging charging)
{
    switch (charging)
    {
    case Charging::OnBattery: return L"En batería";
    case Charging::Charging: return L"Cargando";
    case Charging::Full: return L"Carga completa (conectado)";
    default: return L"Estado de carga desconocido";
    }
}

enum class Link { Unknown, Connected, Disconnected };
using Clock = std::chrono::steady_clock;

struct Device
{
    std::wstring name;
    std::optional<int> battery;
    Charging charging{Charging::Unsupported};
    std::wstring id;
    std::wstring previousLevel;
    std::wstring previousCharge;
    Link link{Link::Unknown};
    bool deferred{};
    int threshold{25};
    std::optional<Clock::time_point> levelTime;
};

struct PanelRow
{
    std::wstring name;
    std::wstring detail;
    std::optional<int> level;
    bool stale{};
    bool headset{};
    std::wstring id;
};

struct Status
{

    std::vector<std::wstring> lines;
    std::optional<int> trayLevel;
    bool failed{};
    Charging trayCharging{Charging::Unsupported};
    std::wstring headsetTooltip;
    std::wstring previousLevel;
    bool retry{};
    std::vector<PanelRow> rows;
    std::wstring lowAlert;
    std::wstring fullAlert;
    std::wstring selectedName;
    bool low{};
    UINT intervalMs{30000};
    std::optional<Clock::time_point> updatedAt;
};

#include "Preferencias.h"

struct BatteryAlerts
{
    std::unordered_set<std::wstring> notified;
    std::unordered_set<std::wstring> charging;

    void Check(std::vector<Device> const& devices, Status& status)
    {
        std::erase_if(charging, [&](auto const& id) {
            return std::none_of(devices.begin(), devices.end(), [&](auto const& d) { return d.id == id; });
        });
        for (auto const& device : devices)
        {
            if (device.link == Link::Disconnected)
            {
                charging.erase(device.id);
                continue;
            }

            if (device.charging == Charging::Charging)
                charging.insert(device.id);
            else if (device.charging == Charging::Full)
            {
                if (charging.erase(device.id))
                {
                    if (!status.fullAlert.empty()) status.fullAlert += L"\n";
                    status.fullAlert += device.name;
                }
            }
            else if (device.charging == Charging::OnBattery)
                charging.erase(device.id);

            if (!device.battery || !device.previousLevel.empty()) continue;
            if (*device.battery >= device.threshold)
            {
                notified.erase(device.id);
                continue;
            }
            // Wait for a confirmed power state when the receiver is busy.
            if (device.charging != Charging::Unsupported && device.charging != Charging::OnBattery) continue;
            if (!notified.insert(device.id).second) continue;
            if (!status.lowAlert.empty()) status.lowAlert += L"\n";
            status.lowAlert += std::to_wstring(*device.battery) + L" % · " + device.name;
        }
    }
};

struct Apartment
{
    Apartment() { init_apartment(); }
    ~Apartment()
    {
        clear_factory_cache();
        uninit_apartment();
    }
};

template<typename T>
T Await(IAsyncOperation<T> const& operation, HANDLE stop, std::chrono::milliseconds timeout = 10s)
{
    if (!stop)
    {
        if (operation.wait_for(timeout) != AsyncStatus::Started) return operation.GetResults();
    }
    else
    {
        auto done = std::make_shared<handle>(CreateEventW(nullptr, TRUE, FALSE, nullptr));
        if (!*done) throw_last_error();
        operation.Completed([done](auto const&, AsyncStatus) noexcept { SetEvent(done->get()); });
        HANDLE events[]{stop, done->get()};
        DWORD wait = WaitForMultipleObjects(ARRAYSIZE(events), events, FALSE, static_cast<DWORD>(timeout.count()));
        if (wait == WAIT_OBJECT_0 + 1) return operation.GetResults();
        if (wait == WAIT_FAILED) throw_last_error();
        if (wait == WAIT_OBJECT_0)
        {
            operation.Cancel();
            throw hresult_error(E_ABORT);
        }
    }
    operation.Cancel();
    throw hresult_error(HRESULT_FROM_WIN32(ERROR_TIMEOUT));
}

bool Stopping(HANDLE stop)
{
    return stop && WaitForSingleObject(stop, 0) == WAIT_OBJECT_0;
}

IInspectable Property(DeviceInformation const& device, hstring const& key)
{
    auto properties = device.Properties();
    return properties.HasKey(key) ? properties.Lookup(key) : nullptr;
}

std::optional<int> Battery(DeviceInformation const& device)
{
    for (auto key : {rawKey, levelKey})
    {
        auto value = Property(device, key).try_as<IPropertyValue>();
        if (!value) continue;
        double number{};
        switch (value.Type())
        {
        case PropertyType::UInt8: number = value.GetUInt8(); break;
        case PropertyType::Int16: number = value.GetInt16(); break;
        case PropertyType::UInt16: number = value.GetUInt16(); break;
        case PropertyType::Int32: number = value.GetInt32(); break;
        case PropertyType::UInt32: number = value.GetUInt32(); break;
        case PropertyType::Int64: number = static_cast<double>(value.GetInt64()); break;
        case PropertyType::UInt64: number = static_cast<double>(value.GetUInt64()); break;
        case PropertyType::Single: number = value.GetSingle(); break;
        case PropertyType::Double: number = value.GetDouble(); break;
        case PropertyType::String:
        {
            auto text = value.GetString();
            wchar_t* end{};
            number = std::wcstol(text.c_str(), &end, 10);
            if (end == text.c_str()) continue;
            while (std::iswspace(*end)) ++end;
            if (*end) continue;
            break;
        }
        default: continue;
        }
        if (number >= 0 && number <= 100 && number == static_cast<int>(number))
            return static_cast<int>(number);
    }
    return {};
}

std::wstring Container(DeviceInformation const& device)
{
    auto value = Property(device, endpointKey).try_as<IPropertyValue>();
    if (!value) return {};
    GUID id{};
    if (value.Type() == PropertyType::Guid) id = value.GetGuid();
    else if (value.Type() == PropertyType::String)
    {
        std::wstring text{value.GetString()};
        if (text.size() == 36) text = L"{" + text + L"}";
        if (FAILED(CLSIDFromString(text.c_str(), &id))) return {};
    }
    if (id == GUID{}) return {};
    wchar_t buffer[39]{};
    StringFromGUID2(id, buffer, ARRAYSIZE(buffer));
    return buffer;
}

#include "HyperX.h"

void ReadBluetooth(std::vector<Device>& devices, std::vector<std::wstring>& errors, HANDLE stop)
{
    std::unordered_map<std::wstring, std::size_t> entries;
    std::vector<std::wstring> containers;
    for (bool lowEnergy : {false, true})
    {
        if (Stopping(stop)) return;
        try
        {
            auto selector = lowEnergy ? BluetoothLEDevice::GetDeviceSelectorFromConnectionStatus(BluetoothConnectionStatus::Connected)
                : BluetoothDevice::GetDeviceSelectorFromConnectionStatus(BluetoothConnectionStatus::Connected);
            auto endpoints = Await(DeviceInformation::FindAllAsync(selector,
                {connectedKey, endpointKey, addressKey, levelKey, rawKey}, DeviceInformationKind::AssociationEndpoint), stop);
            for (auto const& endpoint : endpoints)
            {
                if (Stopping(stop)) return;
                if (!unbox_value_or<bool>(Property(endpoint, connectedKey), false)) continue;
                auto container = Container(endpoint);
                std::wstring id = container;
                if (id.empty()) id = unbox_value_or<hstring>(Property(endpoint, addressKey), hstring{});
                if (id.empty()) id = endpoint.Id();
                for (auto& character : id) character = std::towlower(character);
                auto [entry, added] = entries.try_emplace(id, devices.size());
                if (added)
                {
                    auto name = endpoint.Name();
                    devices.push_back({name.empty() ? L"Dispositivo Bluetooth" : std::wstring{name}, {}, Charging::Unsupported, id});
                    containers.push_back(std::move(container));
                }
                auto& battery = devices[entry->second].battery;
                if (!battery) battery = Battery(endpoint);
            }
        }
        catch (hresult_error const& error)
        {
            errors.push_back(std::wstring{lowEnergy ? L"Bluetooth LE: " : L"Bluetooth: "} + error.message().c_str());
        }
    }
    for (std::size_t index = 0; index < containers.size(); ++index)
    {
        if (Stopping(stop)) return;
        auto& item = devices[index];
        if (item.battery || containers[index].empty()) continue;
        try
        {
            auto filter = std::wstring{containerKey} + L":=\"" + containers[index] + L"\"";
            for (auto const& device : Await(DeviceInformation::FindAllAsync(filter, {levelKey, rawKey}, DeviceInformationKind::Device), stop))
            {
                item.battery = Battery(device);
                if (item.battery) break;
            }
        }
        catch (hresult_error const&) {}
    }
}



struct LastReading
{
    std::wstring name;
    bool headset{};
    std::optional<int> battery;
    Charging charging{Charging::Unknown};
    Clock::time_point levelTime{}, chargeTime{};
    bool missing{};
};

struct ReadingHistory
{
    BatteryAlerts alerts;
    HeadsetPolling polling;
    std::unordered_map<std::wstring, LastReading> saved;

    static std::wstring Age(Clock::duration elapsed)
    {
        auto minutes = std::chrono::duration_cast<std::chrono::minutes>(elapsed).count();
        if (minutes == 0) return L"hace menos de 1 min";
        return L"hace " + std::to_wstring(minutes) + L" min";
    }

    void Merge(std::vector<Device>& devices, Clock::time_point now, bool bluetoothError = false, bool usbError = false)
    {
        // Keep one missed enumeration, or retain history while enumeration itself fails.
        std::unordered_set<std::wstring> missing;
        for (auto const& [id, record] : saved)
        {
            if (std::any_of(devices.begin(), devices.end(), [&](Device const& d) { return d.id == id; })) continue;
            bool failed = record.headset ? usbError : bluetoothError;
            if (!failed && record.missing) continue;
            if (!failed) missing.insert(id);
            devices.push_back({record.name, {}, record.headset ? Charging::Unknown : Charging::Unsupported, id});
        }
        std::unordered_map<std::wstring, LastReading> next;
        for (auto& device : devices)
        {
            if (device.link == Link::Disconnected) continue;
            auto& record = next[device.id];
            auto old = saved.find(device.id);
            if (old != saved.end()) record = old->second;
            record.missing = missing.contains(device.id);
            record.name = device.name;
            record.headset = device.charging != Charging::Unsupported;
            if (device.battery)
            {
                record.battery = device.battery;
                record.levelTime = now;
            }
            else if (record.battery)
            {
                device.battery = record.battery;
                device.previousLevel = Age(now - record.levelTime);
            }
            if (record.battery) device.levelTime = record.levelTime;
            if (device.charging == Charging::Unsupported) continue;
            if (device.charging != Charging::Unknown)
            {
                record.charging = device.charging;
                record.chargeTime = now;
            }
            else if (record.charging != Charging::Unknown)
            {
                device.previousCharge = std::wstring{ChargingText(record.charging)} + L" (" + Age(now - record.chargeTime) + L")";
            }
        }
        saved.swap(next);
    }
};

UINT PollIntervalMs(Device const& device)
{
    if (device.link == Link::Disconnected) return 30000;
    if (device.charging == Charging::Full) return 60000;
    if (device.charging == Charging::Charging) return 15000;
    if (device.battery && device.previousLevel.empty())
    {
        if (*device.battery < 10) return 10000;
        if (*device.battery < 25) return 15000;
    }
    return 30000;
}

std::wstring ElapsedLabel(Clock::duration elapsed)
{
    auto seconds = std::chrono::duration_cast<std::chrono::seconds>(elapsed).count();
    if (seconds <= 0) return L"Ahora mismo";
    if (seconds < 60) return L"Hace " + std::to_wstring(seconds) + L" s";
    if (seconds < 3600) return L"Hace " + std::to_wstring(seconds / 60) + L" min";
    if (seconds < 86400) return L"Hace " + std::to_wstring(seconds / 3600) + L" h";
    auto days = seconds / 86400;
    return L"Hace " + std::to_wstring(days) + (days == 1 ? L" día" : L" días");
}

Status SummarizeDevices(std::vector<Device> const& devices, std::wstring const& preferred = {})
{
    Status status;
    // One scan reads every device, even when the tray is pinned to just one.
    if (!devices.empty()) status.intervalMs = 60000;
    Device const* selected = nullptr;
    for (auto const& device : devices)
    {
        status.intervalMs = (std::min)(status.intervalMs, PollIntervalMs(device));
        bool headset = device.charging != Charging::Unsupported;
        auto name = device.name;
        constexpr std::wstring_view suffix = L" (receptor USB)";
        if (headset && name.ends_with(suffix)) name.resize(name.size() - suffix.size());
        if (device.link == Link::Disconnected)
        {
            status.lines.push_back(device.name + L"   ·   Desconectado");
            status.rows.push_back({name, L"Desconectado · Receptor USB detectado", {}, false, headset, device.id});
            status.headsetTooltip = L"HyperX: Desconectado";
            continue;
        }

        bool stale = !device.previousLevel.empty();
        if (!device.deferred && (stale || (headset && (!device.battery || device.charging == Charging::Unknown))))
            status.retry = true;

        std::wstring detail;
        if (stale) detail = L"Última lectura " + device.previousLevel;
        else if (!device.battery) detail = L"Batería sin datos";
        if (headset)
        {
            std::wstring charge = device.previousCharge.empty() ? ChargingText(device.charging)
                : L"Último estado: " + device.previousCharge;
            if (!status.headsetTooltip.empty()) status.headsetTooltip = L"Varios HyperX · Ver panel";
            else status.headsetTooltip = L"HyperX: " + charge;
            if (!detail.empty()) detail += L" · ";
            detail += charge;
            if (device.link == Link::Connected && !device.battery && !stale) detail = L"Conectado · " + detail;
            if (device.battery && !stale && device.previousCharge.empty()) detail += L" · Receptor USB";
        }
        else if (detail.empty()) detail = L"Bluetooth";

        auto line = name + L"   ·   ";
        if (device.battery) line += std::to_wstring(*device.battery) + L" %   ·   ";
        status.lines.push_back(line + detail);
        status.rows.push_back({name, detail, device.battery, stale, headset, device.id});
        if (!device.battery) continue;
        if (!preferred.empty() && device.id == preferred)
        {
            selected = &device;
            status.selectedName = name;
        }
        else if (status.selectedName.empty() && (!selected ||
            std::pair{stale, *device.battery} < std::pair{!selected->previousLevel.empty(), *selected->battery}))
            selected = &device;
    }

    if (selected)
    {
        status.updatedAt = selected->levelTime;
        status.trayLevel = selected->battery;
        status.previousLevel = selected->previousLevel;
        status.trayCharging = selected->charging;
        status.low = *selected->battery < selected->threshold;
        if (status.selectedName.empty())
        {
            for (auto const& device : devices)
            {
                if (device.battery != selected->battery || device.previousLevel.empty() != selected->previousLevel.empty()) continue;
                if (device.charging != selected->charging) status.trayCharging = Charging::Unsupported;
                status.low |= *device.battery < device.threshold;
            }
        }
    }
    else if (devices.size() == 1 && devices.front().link != Link::Disconnected)
        status.trayCharging = devices.front().charging;
    return status;
}

std::wstring TrayTooltip(Status const& status)
{
    std::wstring tooltip = L"Batería inalámbrica";
    if (status.trayLevel)
    {
        tooltip = status.selectedName.empty() ? L"Nivel más bajo" : status.selectedName;
        tooltip += L" · " + std::to_wstring(*status.trayLevel) + L" %";
        if (!status.previousLevel.empty()) tooltip += L" · Última lectura " + status.previousLevel;
    }
    if (!status.headsetTooltip.empty()) tooltip += L"\n" + status.headsetTooltip;
    return tooltip;
}

Status ReadStatus(HANDLE stop = nullptr, ReadingHistory* history = nullptr, bool force = false)
{
    try
    {
        std::vector<Device> devices;
        std::vector<std::wstring> errors;
        ReadBluetooth(devices, errors, stop);
        bool bluetoothError = !errors.empty();
        bool usbError = false;
        if (Stopping(stop)) return {};
        try
        {
            HeadsetPolling once;
            ReadHeadsets(devices, stop, history ? history->polling : once, force);
        }
        catch (hresult_error const& error)
        {
            usbError = true;
            errors.push_back(std::wstring{L"Receptor USB: "} + error.message().c_str());
        }
        bool failed = devices.empty() && !errors.empty();
        auto readAt = Clock::now();
        if (history) history->Merge(devices, readAt, bluetoothError, usbError);
        std::sort(devices.begin(), devices.end(), [](Device const& a, Device const& b)
        {
            auto order = CompareStringEx(LOCALE_NAME_USER_DEFAULT, 0, a.name.c_str(), -1, b.name.c_str(), -1, nullptr, nullptr, 0);
            return order == CSTR_LESS_THAN;
        });
        BatteryPreferences prefs;
        if (prefs.Load() != ERROR_SUCCESS) prefs = {};
        for (auto& device : devices) device.threshold = prefs.Threshold(device.id);
        auto status = SummarizeDevices(devices, prefs.preferred);
        if (history) history->alerts.Check(devices, status);
        status.failed = failed;
        status.retry |= usbError || bluetoothError;
        // A confirmed disconnection or a successful empty scan is also a fresh status.
        if (!status.trayLevel && !status.retry && !failed &&
            std::none_of(devices.begin(), devices.end(), [](auto const& d) { return d.deferred; }))
            status.updatedAt = readAt;
        for (auto& error : errors) status.lines.push_back(std::move(error));
        if (status.lines.empty()) status.lines.emplace_back(noDevices);
        return status;
    }
    catch (hresult_error const& error)
    {
        return {{L"Error al consultar Bluetooth", std::wstring{error.message()}}, {}, true};
    }
    catch (...)
    {
        return {{L"Error al consultar Bluetooth"}, {}, true};
    }
}

COLORREF TrayColor(bool low)
{
    DWORD light = 1;
    DWORD bytes = sizeof(light);
    RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
        L"SystemUsesLightTheme", RRF_RT_REG_DWORD, nullptr, &light, &bytes);
    HIGHCONTRASTW contrast{sizeof(contrast), 0, nullptr};
    SystemParametersInfoW(SPI_GETHIGHCONTRAST, sizeof(contrast), &contrast, 0);
    if (low)
        return light ? RGB(196, 16, 32) : RGB(255, 98, 105);
    if (contrast.dwFlags & HCF_HIGHCONTRASTON) return GetSysColor(COLOR_WINDOWTEXT);
    return light ? RGB(32, 32, 32) : RGB(255, 255, 255);
}

HICON DrawIcon(std::optional<int> level, Charging charging, COLORREF ink)
{
    constexpr int size = 32;
    constexpr std::array<std::wstring_view, 11> bolt{
        L"    ###  ", L"   ###   ", L"  ###    ", L" ###     ", L"#####    ", L"######## ",
        L"    ###  ", L"   ###   ", L"   ##    ", L"  ##     ", L"  #      "};
    constexpr std::array<std::wstring_view, 11> plug{
        L"  #   #  ", L"  #   #  ", L"  #   #  ", L"#########", L"#########", L" ####### ",
        L"  #####  ", L"   ###   ", L"    #    ", L"    #    ", L"    #    "};
    auto glyph = charging == Charging::Charging ? &bolt : charging == Charging::Full ? &plug : nullptr;
    int barWidth = glyph ? 18 : 26;
    BITMAPINFO bitmap{};
    bitmap.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bitmap.bmiHeader.biWidth = size;
    bitmap.bmiHeader.biHeight = -size;
    bitmap.bmiHeader.biPlanes = 1;
    bitmap.bmiHeader.biBitCount = 32;
    void* bits{};
    HDC dc = CreateCompatibleDC(nullptr);
    HBITMAP image = CreateDIBSection(dc, &bitmap, DIB_RGB_COLORS, &bits, nullptr, 0);
    HBITMAP mask = CreateBitmap(size, size, 1, 1, nullptr);
    int fontHeight = level == 100 ? -18 : glyph ? -21 : -24;
    HFONT font = CreateFontW(fontHeight, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
        DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, ANTIALIASED_QUALITY, DEFAULT_PITCH, L"Segoe UI");
    HICON icon{};
    if (dc && image && mask && font)
    {
        auto oldImage = SelectObject(dc, image);
        auto oldFont = SelectObject(dc, font);
        PatBlt(dc, 0, 0, size, size, BLACKNESS);
        SetBkMode(dc, TRANSPARENT);
        SetTextColor(dc, RGB(255, 255, 255));
        RECT rect{0, 0, size, glyph ? 21 : 27};
        auto number = level ? std::to_wstring(*level) : L"–";
        DrawTextW(dc, number.c_str(), -1, &rect, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        GdiFlush();
        auto pixels = static_cast<uint32_t*>(bits);
        for (int y = 0; y < size; ++y)
        {
            for (int x = 0; x < size; ++x)
            {
                unsigned alpha = pixels[y * size + x] & 0xff;
                if (level && y >= 28 && y < 30 && x >= 3 && x < 3 + barWidth)
                    alpha = (x - 3 < (barWidth * *level + 50) / 100) ? 255 : 85;
                if (glyph && x >= 23 && y >= 21 && (*glyph)[y - 21][x - 23] == L'#')
                    alpha = 255;
                pixels[y * size + x] = (alpha << 24) | ((alpha * GetRValue(ink) / 255) << 16)
                    | ((alpha * GetGValue(ink) / 255) << 8) | (alpha * GetBValue(ink) / 255);
            }
        }
        SelectObject(dc, oldFont);
        SelectObject(dc, oldImage);
        auto oldMask = SelectObject(dc, mask);
        PatBlt(dc, 0, 0, size, size, BLACKNESS);
        SelectObject(dc, oldMask);
        ICONINFO info{TRUE, 0, 0, mask, image};
        icon = CreateIconIndirect(&info);
    }
    if (font) DeleteObject(font);
    if (mask) DeleteObject(mask);
    if (image) DeleteObject(image);
    if (dc) DeleteDC(dc);
    return icon;
}

struct Palette
{
    COLORREF background, card, border, text, secondary, track, accent, onAccent, hover;
    bool dark;
};

Palette PanelColors()
{
    HIGHCONTRASTW contrast{sizeof(contrast)};
    SystemParametersInfoW(SPI_GETHIGHCONTRAST, sizeof(contrast), &contrast, 0);
    if (contrast.dwFlags & HCF_HIGHCONTRASTON)
        return {GetSysColor(COLOR_WINDOW), GetSysColor(COLOR_WINDOW), GetSysColor(COLOR_WINDOWTEXT),
            GetSysColor(COLOR_WINDOWTEXT), GetSysColor(COLOR_WINDOWTEXT), GetSysColor(COLOR_GRAYTEXT),
            GetSysColor(COLOR_HIGHLIGHT), GetSysColor(COLOR_HIGHLIGHTTEXT), GetSysColor(COLOR_BTNFACE), false};
    DWORD light = 1, bytes = sizeof(light);
    RegGetValueW(HKEY_CURRENT_USER, LR"(Software\Microsoft\Windows\CurrentVersion\Themes\Personalize)",
        L"SystemUsesLightTheme", RRF_RT_REG_DWORD, nullptr, &light, &bytes);
    if (!light)
        return {RGB(32,32,32), RGB(45,45,45), RGB(61,61,61), RGB(250,250,250), RGB(203,203,203),
            RGB(82,82,82), RGB(96,205,255), RGB(0,30,44), RGB(62,62,62), true};
    return {RGB(243,245,248), RGB(255,255,255), RGB(222,225,230), RGB(26,28,32), RGB(85,91,99),
        RGB(225,229,234), RGB(0,103,184), RGB(255,255,255), RGB(229,234,240), false};
}

void Rounded(HDC dc, RECT rect, int radius, COLORREF fill, COLORREF edge)
{
    if (rect.right <= rect.left || rect.bottom <= rect.top) return;
    auto brush = SelectObject(dc, GetStockObject(DC_BRUSH));
    auto pen = SelectObject(dc, GetStockObject(DC_PEN));
    SetDCBrushColor(dc, fill);
    SetDCPenColor(dc, edge);
    RoundRect(dc, rect.left, rect.top, rect.right, rect.bottom, radius*2, radius*2);
    SelectObject(dc, pen);
    SelectObject(dc, brush);
}

#include "Events.h"

struct Tray
{
    Status status{{L"Consultando dispositivos…"}, {}, false};
    HICON icon{};
    COLORREF iconColor{};
    std::optional<int> iconLevel;
    Charging iconCharging{Charging::Unsupported};
    std::wstring lastTooltip;
    bool busy{};
    bool editing{};
    bool refreshQueued{};
    std::atomic_bool forceRequest{};
    HMENU openMenu{};
    bool startupEnabled{};
    HWND panel{};
    POINT anchor{};
    unsigned retryCount{};
    UINT taskbarCreated{RegisterWindowMessageW(L"TaskbarCreated")};
    UINT showMenu{RegisterWindowMessageW(showMenuName)};
    handle workerStop{CreateEventW(nullptr, TRUE, FALSE, nullptr)};
    handle workerRequest{CreateEventW(nullptr, FALSE, FALSE, nullptr)};
    std::thread worker;
    std::atomic_bool workerAvailable{};
    std::mutex resultMutex;
    std::optional<Status> pending;

    ~Tray() { Stop(); }

    void Update(HWND window, bool add)
    {
        COLORREF color = TrayColor(status.low);
        auto charging = status.trayCharging;
        if (charging != Charging::Charging && charging != Charging::Full) charging = Charging::Unsupported;
        auto tooltip = TrayTooltip(status);
        bool redraw = !icon || iconLevel != status.trayLevel || iconCharging != charging || iconColor != color;
        if (!redraw && !add && tooltip == lastTooltip) return;
        if (redraw)
        {
            if (HICON next = DrawIcon(status.trayLevel, charging, color))
            {
                if (icon) DestroyIcon(icon);
                icon = next;
                iconColor = color;
                iconLevel = status.trayLevel;
                iconCharging = charging;
            }
        }
        NOTIFYICONDATAW data{sizeof(data)};
        data.hWnd = window;
        data.uID = 1;
        data.uCallbackMessage = trayMessage;
        data.hIcon = icon ? icon : LoadIconW(nullptr, IDI_APPLICATION);
        data.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP | NIF_SHOWTIP;
        wcsncpy_s(data.szTip, tooltip.c_str(), _TRUNCATE);
        lastTooltip = std::move(tooltip);
        if (add || !Shell_NotifyIconW(NIM_MODIFY, &data))
        {
            Shell_NotifyIconW(NIM_ADD, &data);
            data.uVersion = NOTIFYICON_VERSION_4;
            Shell_NotifyIconW(NIM_SETVERSION, &data);
        }
    }

    void Publish(HWND window, Status result)
    {
        {
            std::lock_guard lock(resultMutex);
            pending = std::move(result);
        }
        PostMessageW(window, resultMessage, 0, 0);
    }

    void ShowResult(HWND window)
    {
        {
            std::lock_guard lock(resultMutex);
            if (!pending) return;
            status = std::move(*pending);
            pending.reset();
        }
        busy = false;
        if (openMenu) UpdateMenuLines();
        if (panel && IsWindowVisible(panel)) FillPanel();
        // Schedule just one wake-up after the scan. A retry replaces a later poll.
        UINT delay = status.intervalMs;
        if ((status.retry || status.failed) && retryCount < 2)
        {
            ++retryCount;
            delay = (std::min)(delay, retryCount == 1 ? 3000u : 12000u);
        }
        else retryCount = 0;
        if (workerAvailable) SetTimer(window, 1, delay, nullptr);
        Update(window, false);
        if (!status.lowAlert.empty() || !status.fullAlert.empty())
        {
            bool both = !status.lowAlert.empty() && !status.fullAlert.empty();
            auto title = both ? L"Batería inalámbrica" : status.lowAlert.empty() ? L"Carga completa" : L"Batería baja";
            auto body = both ? L"Batería baja: " + status.lowAlert + L"\nCarga completa: " + status.fullAlert
                             : status.lowAlert.empty() ? status.fullAlert : status.lowAlert;
            NOTIFYICONDATAW notice{sizeof(notice)};
            notice.hWnd = window;
            notice.uID = 1;
            notice.uFlags = NIF_INFO;
            notice.dwInfoFlags = NIIF_INFO | NIIF_NOSOUND | NIIF_RESPECT_QUIET_TIME;
            wcscpy_s(notice.szInfoTitle, title);
            wcsncpy_s(notice.szInfo, body.c_str(), _TRUNCATE);
            Shell_NotifyIconW(NIM_MODIFY, &notice);
        }
        if (refreshQueued)
        {
            refreshQueued = false;
            Refresh(window, true);
        }
    }

    void Start(HWND window)
    {
        try
        {
            if (!workerStop || !workerRequest) throw_last_error();
            workerAvailable = true;
            worker = std::thread([this, window]
            {
                try
                {
                    // WinRT caches activation factories across refreshes, so keep the MTA alive until exit.
                    Apartment apartment;
                    DeviceEvents watcher;
                    watcher.Start(window);
                    ReadingHistory history;
                    HANDLE events[]{workerStop.get(), workerRequest.get()};
                    while (WaitForMultipleObjects(ARRAYSIZE(events), events, FALSE, INFINITE) == WAIT_OBJECT_0 + 1)
                    {
                        auto result = ReadStatus(workerStop.get(), &history, forceRequest.exchange(false));
                        if (Stopping(workerStop.get())) break;
                        Publish(window, std::move(result));
                    }
                }
                catch (hresult_error const& error)
                {
                    workerAvailable = false;
                    Publish(window, {{L"Error al iniciar Bluetooth", std::wstring{error.message()}}, {}, true});
                }
                workerAvailable = false;
            });
        }
        catch (...)
        {
            workerAvailable = false;
            status = {{L"Error al iniciar la consulta de Bluetooth"}, {}, true};
            Update(window, false);
        }
    }

    void Refresh(HWND window, bool force = false)
    {
        if (!workerAvailable) return;
        if (busy)
        {
            refreshQueued |= force;
            return;
        }
        if (force) retryCount = 0;
        forceRequest = force;
        busy = SetEvent(workerRequest.get()) != FALSE;
        if (busy) KillTimer(window, 1);
        else SetTimer(window, 1, status.intervalMs, nullptr);
        if (busy && panel)
        {
            SetDlgItemTextW(panel, 1002, L"Actualizando…");
            InvalidateRect(GetDlgItem(panel, 1002), nullptr, FALSE);
        }
    }

    void Stop()
    {
        if (!worker.joinable()) return;
        SetEvent(workerStop.get());
        worker.join();
    }

    void UpdateElapsed()
    {
        KillTimer(panel, elapsedTimer);
        std::wstring text = busy ? L"Actualizando…" : L"Sin lectura";
        if (status.updatedAt)
        {
            auto age = Clock::now() - *status.updatedAt;
            text = ElapsedLabel(age);
            // Only repaint the label at its next change, never poll hardware here.
            if (IsWindowVisible(panel))
            {
                auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(age).count();
                UINT step = age < 60s ? 1000 : 60000;
                SetTimer(panel, elapsedTimer, step - static_cast<UINT>(ms % step), nullptr);
            }
        }
        SetDlgItemTextW(panel, elapsedControl, text.c_str());
    }

    void FillPanel()
    {
        HWND list = GetDlgItem(panel, 1001);
        int first = static_cast<int>(SendMessageW(list, LB_GETTOPINDEX, 0, 0));
        SendMessageW(list, WM_SETREDRAW, FALSE, 0);
        SendMessageW(list, LB_RESETCONTENT, 0, 0);
        for (auto const& line : status.lines)
            SendMessageW(list, LB_ADDSTRING, 0, reinterpret_cast<LPARAM>(line.c_str()));
        SendMessageW(list, LB_SETTOPINDEX, first, 0);
        SendMessageW(list, WM_SETREDRAW, TRUE, 0);
        SetDlgItemTextW(panel, 1002, busy ? L"Actualizando…" : L"Actualizar ahora");

        startupEnabled = StartupEnabled();
        colors = PanelColors();
        BOOL dark = colors.dark;
        DwmSetWindowAttribute(panel, DWMWA_USE_IMMERSIVE_DARK_MODE, &dark, sizeof(dark));
        DWM_WINDOW_CORNER_PREFERENCE corners = DWMWCP_ROUND;
        DwmSetWindowAttribute(panel, DWMWA_WINDOW_CORNER_PREFERENCE, &corners, sizeof(corners));
        DwmSetWindowAttribute(panel, DWMWA_BORDER_COLOR, &colors.border, sizeof(colors.border));
        MONITORINFO monitor{sizeof(monitor)};
        GetMonitorInfoW(MonitorFromPoint(anchor, MONITOR_DEFAULTTONEAREST), &monitor);
        auto work = monitor.rcWork;
        int width = Px(384);
        int rowHeight = Px(104);
        int limit = std::clamp(static_cast<int>((work.bottom - work.top - Px(180)) / rowHeight), 1, 4);
        int rows = std::clamp(static_cast<int>(status.lines.size()), 1, limit);
        int height = Px(160) + rows * rowHeight;
        int x = std::clamp(anchor.x - width / 2, work.left + 8L, (std::max)(work.left + 8L, work.right - width - 8));
        int y = anchor.y < (work.top + work.bottom) / 2 ? work.top + 10 : work.bottom - height - 10;
        SetWindowPos(panel, HWND_TOPMOST, x, y, width, height, SWP_NOACTIVATE);
        SendMessageW(list, LB_SETITEMHEIGHT, 0, rowHeight);
        MoveWindow(list, Px(14), Px(52), width - Px(28), rows * rowHeight, TRUE);
        MoveWindow(GetDlgItem(panel, IDCANCEL), width-Px(46), Px(10), Px(32), Px(32), TRUE);
        MoveWindow(GetDlgItem(panel, startupCommand), Px(14), height-Px(96), width-Px(28), Px(36), TRUE);
        MoveWindow(GetDlgItem(panel, 1002), Px(14), height-Px(49), Px(34), Px(34), TRUE);
        MoveWindow(GetDlgItem(panel, elapsedControl), Px(58), height-Px(49), Px(112), Px(34), TRUE);
        MoveWindow(GetDlgItem(panel, preferencesCommand), Px(176), height-Px(49), Px(102), Px(34), TRUE);
        MoveWindow(GetDlgItem(panel, 1003), Px(286), height-Px(49), Px(84), Px(34), TRUE);
        UpdateElapsed();
        RedrawWindow(panel, nullptr, nullptr, RDW_INVALIDATE | RDW_ALLCHILDREN | RDW_ERASE);
    }

    Palette colors = PanelColors();
    int Px(int n) const { return MulDiv(n, GetDpiForWindow(panel), 96); }

    void Label(HDC dc, RECT rect, std::wstring const& text, int size, COLORREF color,
               int weight = FW_NORMAL, UINT align = DT_LEFT, bool symbol = false)
    {
        HFONT font = CreateFontW(-Px(size), 0, 0, 0, weight, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
            OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH,
            symbol ? L"Segoe Fluent Icons" : L"Segoe UI");
        auto old = SelectObject(dc, font);
        SetTextColor(dc, color);
        SetBkMode(dc, TRANSPARENT);
        UINT format = DT_NOPREFIX | DT_END_ELLIPSIS | align;
        if (!(align & DT_WORDBREAK)) format |= DT_SINGLELINE | DT_VCENTER;
        DrawTextW(dc, text.c_str(), -1, &rect, format);
        SelectObject(dc, old);
        DeleteObject(font);
    }

    void PaintRow(DRAWITEMSTRUCT const& draw)
    {
        auto dc = draw.hDC;
        RECT box = draw.rcItem;
        SetDCBrushColor(dc, colors.background);
        FillRect(dc, &box, static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
        if (draw.itemID >= status.lines.size()) return;
        box.top += Px(3);
        box.bottom -= Px(3);
        Rounded(dc, box, Px(8), colors.card, colors.border);
        if (draw.itemID >= status.rows.size())
        {
            InflateRect(&box, -Px(16), -Px(16));
            Label(dc, box, status.lines[draw.itemID], 14, colors.secondary, FW_NORMAL, DT_WORDBREAK);
            return;
        }
        auto const& row = status.rows[draw.itemID];
        LONG left = box.left + Px(15), right = box.right - Px(15), top = box.top;
        Label(dc, {left, top+Px(10), left+Px(24), top+Px(35)}, row.headset ? L"\uE7F6" : L"\uE702",
            19, colors.accent, FW_NORMAL, DT_CENTER, true);
        Label(dc, {left+Px(34), top+Px(10), right-Px(61), top+Px(34)}, row.name, 14, colors.text, FW_SEMIBOLD);
        Label(dc, {right-Px(60), top+Px(9), right, top+Px(35)}, row.level ? std::to_wstring(*row.level)+L" %" : L"—",
            17, row.stale ? colors.secondary : colors.text, FW_SEMIBOLD, DT_RIGHT);
        Label(dc, {left+Px(34), top+Px(35), right, top+Px(73)}, row.detail, 13, colors.secondary, FW_NORMAL, DT_WORDBREAK);
        RECT track{left, box.bottom-Px(20), right, box.bottom-Px(15)};
        Rounded(dc, track, Px(3), colors.track, colors.track);
        if (row.level)
        {
            track.right = left + MulDiv(right-left, *row.level, 100);
            COLORREF tint = row.stale ? colors.secondary : colors.accent;
            Rounded(dc, track, Px(3), tint, tint);
        }
    }

    void ToggleStartup(HWND owner)
    {
        bool enable = !StartupEnabled();
        auto error = SetStartup(enable);
        startupEnabled = StartupEnabled();
        if (panel) InvalidateRect(GetDlgItem(panel, startupCommand), nullptr, TRUE);
        if (error != ERROR_SUCCESS || startupEnabled != enable)
            MessageBoxW(owner, L"Windows no pudo guardar la preferencia de inicio.", L"Batería inalámbrica", MB_ICONWARNING);
    }

    void PaintStartup(DRAWITEMSTRUCT const& draw)
    {
        auto dc = draw.hDC;
        RECT box = draw.rcItem;
        SetDCBrushColor(dc, colors.background);
        FillRect(dc, &box, static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
        if (draw.itemState & ODS_SELECTED) Rounded(dc, box, Px(5), colors.hover, colors.hover);
        Label(dc, {Px(5), 0, box.right-Px(148), box.bottom}, L"Iniciar con Windows", 14, colors.text);
        Label(dc, {box.right-Px(142), 0, box.right-Px(56), box.bottom},
            startupEnabled ? L"Activado" : L"Desactivado", 13, colors.secondary, FW_NORMAL, DT_RIGHT);
        RECT track{box.right-Px(46), Px(8), box.right-Px(5), Px(28)};
        Rounded(dc, track, Px(10), startupEnabled ? colors.accent : colors.background,
            startupEnabled ? colors.accent : colors.secondary);
        LONG left = startupEnabled ? track.right-Px(16) : track.left+Px(4);
        COLORREF dot = startupEnabled ? colors.onAccent : colors.secondary;
        Rounded(dc, {left, Px(12), left+Px(12), Px(24)}, Px(6), dot, dot);
        if ((draw.itemState & ODS_FOCUS) && !(draw.itemState & ODS_NOFOCUSRECT)) DrawFocusRect(dc, &box);
    }

    void PaintAction(DRAWITEMSTRUCT const& draw)
    {
        HDC dc = draw.hDC;
        RECT box = draw.rcItem;
        bool refresh = draw.CtlID == 1002;
        bool primary = refresh && !busy;
        bool close = draw.CtlID == IDCANCEL;
        bool hot = (draw.itemState & ODS_HOTLIGHT) || (SendMessageW(draw.hwndItem, BM_GETSTATE, 0, 0) & BST_HOT);
        bool pressed = (draw.itemState & ODS_SELECTED) != 0;
        SetDCBrushColor(dc, colors.background);
        FillRect(dc, &box, static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
        COLORREF fill = close ? colors.background : colors.card;
        if (hot || pressed) fill = colors.hover;
        if (primary) fill = pressed ? GetSysColor(COLOR_HIGHLIGHT) : colors.accent;
        auto ink = primary ? colors.onAccent : colors.text;
        Rounded(dc, box, Px(5), fill, (primary || close) ? fill : colors.border);
        if (close) Label(dc, box, L"\uE8BB", 12, ink, FW_NORMAL, DT_CENTER, true);
        else if (refresh) Label(dc, box, L"\uE72C", 16, busy ? colors.secondary : ink, FW_NORMAL, DT_CENTER, true);
        else
        {
            wchar_t caption[64]{};
            GetWindowTextW(draw.hwndItem, caption, ARRAYSIZE(caption));
            auto glyph = draw.CtlID == preferencesCommand ? L"\uE713" : L"\uE7E8";
            Label(dc, {0, 0, Px(32), box.bottom}, glyph,
                14, ink, FW_NORMAL, DT_CENTER, true);
            box.left += Px(20);
            Label(dc, box, caption, 14, ink, FW_NORMAL, DT_CENTER);
        }
        if ((draw.itemState & ODS_FOCUS) && !(draw.itemState & ODS_NOFOCUSRECT))
        {
            RECT outline = draw.rcItem;
            InflateRect(&outline, -Px(3), -Px(3));
            DrawFocusRect(dc, &outline);
        }
    }

    static INT_PTR CALLBACK PanelProc(HWND dialog, UINT msg, WPARAM wp, LPARAM lp)
    {
        if (msg == WM_INITDIALOG)
        {
            SetWindowLongPtrW(dialog, DWLP_USER, lp);
            SetWindowTextW(dialog, L"Batería inalámbrica");
            HWND tip = CreateWindowExW(WS_EX_TOPMOST | WS_EX_NOACTIVATE, TOOLTIPS_CLASSW, nullptr,
                WS_POPUP | TTS_ALWAYSTIP | TTS_NOPREFIX, 0, 0, 0, 0, dialog, nullptr, GetModuleHandleW(nullptr), nullptr);
            if (tip)
            {
                TOOLINFOW tool{sizeof(tool)};
                tool.uFlags = TTF_IDISHWND | TTF_SUBCLASS;
                tool.hwnd = dialog;
                tool.uId = reinterpret_cast<UINT_PTR>(GetDlgItem(dialog, 1002));
                tool.lpszText = LPSTR_TEXTCALLBACKW;
                SendMessageW(tip, TTM_ADDTOOLW, 0, reinterpret_cast<LPARAM>(&tool));
            }
            return TRUE;
        }
        auto self = reinterpret_cast<Tray*>(GetWindowLongPtrW(dialog, DWLP_USER));
        if (!self) return FALSE;
        if (msg == WM_CTLCOLORSTATIC && reinterpret_cast<HWND>(lp) == GetDlgItem(dialog, elapsedControl))
        {
            auto dc = reinterpret_cast<HDC>(wp);
            SetTextColor(dc, self->colors.secondary);
            SetBkColor(dc, self->colors.background);
            SetDCBrushColor(dc, self->colors.background);
            return reinterpret_cast<INT_PTR>(GetStockObject(DC_BRUSH));
        }
        if (msg == WM_SHOWWINDOW && !wp) KillTimer(dialog, elapsedTimer);
        if (msg == WM_TIMER && wp == elapsedTimer)
        {
            if (IsWindowVisible(dialog)) self->UpdateElapsed();
            return TRUE;
        }
        if (msg == WM_NOTIFY && reinterpret_cast<NMHDR*>(lp)->code == TTN_GETDISPINFOW)
        {
            auto tip = reinterpret_cast<NMTTDISPINFOW*>(lp);
            GetDlgItemTextW(dialog, 1002, tip->szText, ARRAYSIZE(tip->szText));
            return TRUE;
        }
        if (msg == WM_ERASEBKGND)
        {
            auto dc = reinterpret_cast<HDC>(wp);
            RECT rect{};
            GetClientRect(dialog, &rect);
            SetDCBrushColor(dc, self->colors.background);
            FillRect(dc, &rect, static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
            self->Label(dc, {self->Px(19), 0, rect.right-self->Px(50), self->Px(52)},
                L"Batería inalámbrica", 17, self->colors.text, FW_SEMIBOLD);
            return TRUE;
        }
        if (msg == WM_DRAWITEM)
        {
            auto& draw = *reinterpret_cast<DRAWITEMSTRUCT*>(lp);
            if (wp == 1001) self->PaintRow(draw);
            else if (wp == startupCommand) self->PaintStartup(draw);
            else self->PaintAction(draw);
            return TRUE;
        }
        if (msg == WM_THEMECHANGED || msg == WM_SETTINGCHANGE || msg == WM_SYSCOLORCHANGE)
        {
            if (self->panel && IsWindowVisible(dialog)) self->FillPanel();
        }
        if (msg == WM_CLOSE || (msg == WM_ACTIVATE && LOWORD(wp) == WA_INACTIVE)
            || (msg == WM_COMMAND && LOWORD(wp) == IDCANCEL))
        {
            ShowWindow(dialog, SW_HIDE);
            return TRUE;
        }
        if (msg == WM_COMMAND)
        {
            HWND owner = GetWindow(dialog, GW_OWNER);
            if (LOWORD(wp) == startupCommand) { self->ToggleStartup(owner); return TRUE; }
            if (LOWORD(wp) == preferencesCommand) { self->Settings(owner); return TRUE; }
            if (LOWORD(wp) == 1002 || LOWORD(wp) == IDOK) { self->Refresh(owner, true); return TRUE; }
            if (LOWORD(wp) == 1003) { PostMessageW(owner, WM_CLOSE, 0, 0); return TRUE; }
        }
        return FALSE;
    }

    void Settings(HWND window)
    {
        if (editing) return;
        editing = true;
        bool reopen = panel && IsWindowVisible(panel);
        if (reopen) ShowWindow(panel, SW_HIDE);
        bool saved = EditPreferences(window, status.rows);
        editing = false;
        if (!IsWindow(window)) return;
        if (reopen) OpenPanel(window, anchor, saved);
        else if (saved) Refresh(window, true);
    }

    void OpenPanel(HWND window, POINT position, bool refresh = true)
    {
        if (editing) return;
        if (!panel)
            panel = CreateDialogParamW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(101), window, PanelProc,
                reinterpret_cast<LPARAM>(this));
        if (!panel) { Menu(window, position); return; }
        anchor = position;
        if (refresh) Refresh(window, true);
        FillPanel();
        ShowWindow(panel, SW_SHOW);
        UpdateElapsed();
        SetForegroundWindow(panel);
        SendMessageW(panel, WM_CHANGEUISTATE, MAKEWPARAM(UIS_SET, UISF_HIDEFOCUS), 0);
        SetFocus(GetDlgItem(panel, 1002));
    }

    void UpdateMenuLines()
    {
        while (GetMenuItemCount(openMenu) > 5)
            if (!RemoveMenu(openMenu, 0, MF_BYPOSITION)) break;
        UINT row = 0;
        for (auto line : status.lines)
        {
            for (std::size_t i = 0; (i = line.find(L'&', i)) != std::wstring::npos; i += 2)
                line.insert(i, 1, L'&');
            InsertMenuW(openMenu, row++, MF_BYPOSITION | MF_STRING | MF_GRAYED, 0, line.c_str());
        }
    }

    void Menu(HWND window, POINT position)
    {
        if (openMenu || editing) return;
        HMENU menu = CreatePopupMenu();
        if (!menu) return;
        openMenu = menu;
        Refresh(window, true);
        AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
        AppendMenuW(menu, MF_STRING, refreshCommand, L"Actualizar ahora");
        AppendMenuW(menu, MF_STRING, preferencesCommand, L"Ajustes…");
        AppendMenuW(menu, MF_STRING | (StartupEnabled() ? MF_CHECKED : MF_UNCHECKED), startupCommand, L"Iniciar con Windows");
        AppendMenuW(menu, MF_STRING, exitCommand, L"Salir");
        UpdateMenuLines();
        SetForegroundWindow(window);
        UINT command = TrackPopupMenu(menu, TPM_RETURNCMD | TPM_NONOTIFY | TPM_RIGHTBUTTON,
            position.x, position.y, 0, window, nullptr);
        DestroyMenu(menu);
        openMenu = nullptr;
        PostMessageW(window, WM_NULL, 0, 0);
        if (command == refreshCommand) Refresh(window, true);
        if (command == preferencesCommand) Settings(window);
        if (command == startupCommand) ToggleStartup(window);
        if (command == exitCommand) DestroyWindow(window);
    }

    void Remove(HWND window)
    {
        NOTIFYICONDATAW data{sizeof(data)};
        data.hWnd = window;
        data.uID = 1;
        Shell_NotifyIconW(NIM_DELETE, &data);
        if (icon) DestroyIcon(icon);
    }
};

LRESULT CALLBACK WindowProc(HWND window, UINT message, WPARAM wparam, LPARAM lparam)
{
    if (message == WM_NCCREATE)
    {
        auto creation = reinterpret_cast<CREATESTRUCTW*>(lparam);
        SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(creation->lpCreateParams));
    }
    auto tray = reinterpret_cast<Tray*>(GetWindowLongPtrW(window, GWLP_USERDATA));
    if (!tray) return DefWindowProcW(window, message, wparam, lparam);
    if (message == tray->taskbarCreated)
    {
        tray->Update(window, true);
        return 0;
    }
    if (message == tray->showMenu)
    {
        NOTIFYICONIDENTIFIER id{sizeof(id)};
        id.hWnd = window;
        id.uID = 1;
        RECT rect{};
        POINT position{};
        if (SUCCEEDED(Shell_NotifyIconGetRect(&id, &rect))) position = {rect.left, rect.top};
        else if (SystemParametersInfoW(SPI_GETWORKAREA, 0, &rect, 0)) position = {rect.right - 16, rect.bottom - 16};
        else GetCursorPos(&position);
        tray->OpenPanel(window, position);
        return 0;
    }
    switch (message)
    {
    case WM_CREATE:
        tray->Update(window, true);
        tray->Start(window);
        tray->Refresh(window);
        return 0;
    case devicesChangedMessage:
        SetTimer(window, 3, 350, nullptr);
        return 0;
    case WM_POWERBROADCAST:
        if (wparam == PBT_APMRESUMEAUTOMATIC || wparam == PBT_APMRESUMESUSPEND)
            SetTimer(window, 3, 350, nullptr);
        return TRUE;
    case WM_TIMER:
        if (wparam == 3)
        {
            KillTimer(window, 3);
            tray->Refresh(window, true);
            return 0;
        }
        if (wparam == 1) tray->Refresh(window);
        return 0;
    case WM_SETTINGCHANGE:
    case WM_THEMECHANGED:
    case WM_SYSCOLORCHANGE:
        tray->Update(window, false);
        return 0;
    case trayMessage:
        switch (LOWORD(lparam))
        {
        case NIN_BALLOONUSERCLICK:
            PostMessageW(window, tray->showMenu, 0, 0);
            return 0;
        case NIN_SELECT:
        case NIN_KEYSELECT:
        case WM_CONTEXTMENU:
        {
            POINT position{static_cast<short>(LOWORD(wparam)), static_cast<short>(HIWORD(wparam))};
            if (position.x == -1 && position.y == -1) GetCursorPos(&position);
            if (LOWORD(lparam) == WM_CONTEXTMENU) tray->Menu(window, position);
            else tray->OpenPanel(window, position);
            return 0;
        }
        }
        break;
    case resultMessage:
        tray->ShowResult(window);
        return 0;
    case WM_DESTROY:
        KillTimer(window, 1);
        KillTimer(window, 3);
        tray->Remove(window);
        tray->Stop();
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(window, message, wparam, lparam);
}

int Check()
{
    AttachConsole(ATTACH_PARENT_PROCESS);
    Status status;
    try
    {
        Apartment apartment;
        status = ReadStatus();
    }
    catch (hresult_error const& error)
    {
        status = {{L"Error al iniciar Bluetooth", std::wstring{error.message()}}, {}, true};
    }
    HANDLE output = GetStdHandle(status.failed ? STD_ERROR_HANDLE : STD_OUTPUT_HANDLE);
    if (output && output != INVALID_HANDLE_VALUE)
    {
        std::wstring lines;
        for (auto const& line : status.lines) lines += line + L"\r\n";
        DWORD mode{}, written{};
        if (GetConsoleMode(output, &mode)) WriteConsoleW(output, lines.data(), static_cast<DWORD>(lines.size()), &written, nullptr);
        else
        {
            auto utf8 = to_string(lines);
            WriteFile(output, utf8.data(), static_cast<DWORD>(utf8.size()), &written, nullptr);
        }
    }
    return status.failed ? 1 : 0;
}
}

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR, int)
{
    SetProcessDPIAware();
    int count{};
    auto args = CommandLineToArgvW(GetCommandLineW(), &count);
    bool check{}, startup{}, removeStartup{};
    if (args)
    {
        for (int i = 1; i < count; ++i)
        {
            std::wstring_view option{args[i]};
            check |= option == L"--comprobar";
            startup |= option == L"--inicio";
            removeStartup |= option == L"--quitar-inicio";
        }
        LocalFree(args);
    }
    if (removeStartup) return SetStartup(false) == ERROR_SUCCESS ? 0 : 1;
    if (check) return Check();

    handle mutex{CreateMutexW(nullptr, TRUE, L"Local\\BateriaBluetooth-D788ADB4")};
    if (!mutex) return 1;
    if (GetLastError() == ERROR_ALREADY_EXISTS)
    {
        if (startup) return 0;
        if (HWND existing = FindWindowW(windowClass, nullptr))
        {
            DWORD process{};
            GetWindowThreadProcessId(existing, &process);
            AllowSetForegroundWindow(process);
            PostMessageW(existing, RegisterWindowMessageW(showMenuName), 0, 0);
        }
        return 0;
    }
    WNDCLASSW cls{};
    cls.lpfnWndProc = WindowProc;
    cls.hInstance = instance;
    cls.lpszClassName = windowClass;
    cls.hIcon = LoadIconW(instance, MAKEINTRESOURCEW(1));
    if (!RegisterClassW(&cls)) return 1;
    Tray tray;
    HWND window = CreateWindowExW(WS_EX_TOOLWINDOW, windowClass, L"Batería inalámbrica",
        WS_OVERLAPPED, 0, 0, 0, 0, nullptr, nullptr, instance, &tray);
    if (!window) return 1;
    MSG message{};
    while (GetMessageW(&message, nullptr, 0, 0) > 0)
    {
        if (tray.panel && IsWindowVisible(tray.panel) && IsDialogMessageW(tray.panel, &message)) continue;
        TranslateMessage(&message);
        DispatchMessageW(&message);
    }
    return 0;
}
