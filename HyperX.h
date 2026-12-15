std::optional<uint8_t> ParseHeadsetReply(std::array<uint8_t, 6> const& request, uint8_t const* bytes, std::size_t length)
{
    if (length <= request.size() || !std::equal(request.begin(), request.end(), bytes)) return {};
    auto value = bytes[request.size()];
    if (request.back() == headsetBatteryCommand && value > 100) return {};
    return value;
}

Charging DecodeCharging(std::optional<uint8_t> value)
{
    switch (value.value_or(0xff))
    {
    case 0: return Charging::OnBattery;
    case 1: return Charging::Charging;
    case 2: return Charging::Full;
    default: return Charging::Unknown;
    }
}

std::optional<uint8_t> ReadHeadsetValue(HidDevice const& hid, uint8_t command, HANDLE stop)
{
    try
    {
        if (Stopping(stop)) return {};
        const std::array<uint8_t, 6> request{0x0c, 2, 3, 1, 0, command};
        struct Reply
        {
            handle ready{CreateEventW(nullptr, TRUE, FALSE, nullptr)};
            std::atomic<int> value{-1};
        };
        auto reply = std::make_shared<Reply>();
        if (!reply->ready) return {};
        auto subscription = hid.InputReportReceived(auto_revoke, [reply, request](auto const&, HidInputReportReceivedEventArgs const& args) noexcept
        {
            try
            {
                auto data = args.Report().Data();
                auto value = ParseHeadsetReply(request, data.data(), data.Length());
                if (!value) return;
                int pending = -1;
                if (reply->value.compare_exchange_strong(pending, *value)) SetEvent(reply->ready.get());
            }
            catch (hresult_error const&) {}
        });
        auto report = hid.CreateOutputReport(request.front());
        auto capacity = report.Data().Capacity();
        if (capacity < request.size()) return {};
        Buffer data(capacity);
        data.Length(capacity);
        std::fill_n(data.data(), capacity, uint8_t{});
        std::copy(request.begin(), request.end(), data.data());
        report.Data(data);
        Await(hid.SendOutputReportAsync(report), stop, 2s);
        HANDLE events[]{reply->ready.get(), stop};
        if (WaitForMultipleObjects(stop ? ARRAYSIZE(events) : 1, events, FALSE, 1500) == WAIT_OBJECT_0)
            return static_cast<uint8_t>(reply->value.load());
    }
    catch (hresult_error const&) {}
    return {};
}


// El receptor 03F0:06BE sigue enumerado aunque pierda el enlace inalámbrico.
// https://github.com/platorp/HyperX-Cloud-III-3-S-Audio-Switcher#how-it-works
constexpr uint8_t headsetLinkCommand = 0x02;

Link DecodeLink(std::optional<uint8_t> value)
{
    if (value == 0) return Link::Disconnected;
    if (value == 2) return Link::Connected;
    return Link::Unknown;
}

struct HeadsetPolling
{
    struct Receiver
    {
        unsigned failures{};
        Clock::time_point next{};

        void Record(Device& item, Clock::time_point now)
        {
            if (item.link == Link::Disconnected || (item.battery && item.charging != Charging::Unknown))
            {
                *this = {};
                return;
            }

            // Tras un reintento rápido, mantener el intervalo normal si hay datos parciales.
            // Espaciar las consultas solo cuando el receptor deja de responder del todo.
            if (failures < 4) ++failures;
            if (failures < 2) return;
            item.deferred = true;
            bool partial = item.battery || item.charging != Charging::Unknown;
            next = partial ? Clock::time_point{} : now + (failures == 2 ? 50s : failures == 3 ? 110s : 230s);
        }
    };
    std::unordered_map<std::wstring, Receiver> receivers;
};

void ReadHeadsets(std::vector<Device>& devices, HANDLE stop, HeadsetPolling& polling, bool force)
{
    auto selector = HidDevice::GetDeviceSelector(0x01c0, 1, 0x03f0, 0x06be);
    HeadsetPolling current;
    for (auto const& entry : Await(DeviceInformation::FindAllAsync(selector), stop))
    {
        if (Stopping(stop)) return;
        auto& item = devices.emplace_back(Device{L"HyperX Cloud III S Wireless (receptor USB)", {}, Charging::Unknown, std::wstring{entry.Id()}});
        auto& receiver = current.receivers[item.id];
        if (auto it = polling.receivers.find(item.id); it != polling.receivers.end())
            receiver = it->second;
        if (!force && Clock::now() < receiver.next)
        {
            item.deferred = true;
            continue;
        }

        // Abrir solo para esta lectura. Cada consulta filtra su propia respuesta
        // y revoca el manejador al terminar, incluso si hay otro lector activo.
        try
        {
            auto hid = Await(HidDevice::FromIdAsync(entry.Id(), FileAccessMode::ReadWrite), stop, 2s);
            if (hid)
            {
                item.link = DecodeLink(ReadHeadsetValue(hid, headsetLinkCommand, stop));
                if (item.link != Link::Disconnected)
                {
                    item.battery = ReadHeadsetValue(hid, headsetBatteryCommand, stop);
                    item.charging = DecodeCharging(ReadHeadsetValue(hid, headsetChargingCommand, stop));
                }
            }
        }
        catch (hresult_error const&) {}
        receiver.Record(item, Clock::now());
    }
    polling.receivers.swap(current.receivers);
}
