#pragma once

constexpr wchar_t preferencesKey[] = LR"(Software\BateriaBluetooth\Preferencias)";
constexpr wchar_t preferencesValue[] = L"Configuracion";

struct BatteryPreferences
{
    std::wstring preferred;
    std::unordered_map<std::wstring, int> thresholds;

    int Threshold(std::wstring const& id) const
    {
        auto it = thresholds.find(id);
        return it == thresholds.end() ? 25 : it->second;
    }

    // One REG_MULTI_SZ keeps both settings together. Each line is "P<id>" or "<percent>:<id>".
    LSTATUS Load()
    {
        DWORD bytes{};
        auto read = [&](wchar_t* buffer) {
            return RegGetValueW(HKEY_CURRENT_USER, preferencesKey, preferencesValue,
                RRF_RT_REG_MULTI_SZ, nullptr, buffer, &bytes);
        };
        auto status = read(nullptr);
        if (status == ERROR_FILE_NOT_FOUND || status == ERROR_PATH_NOT_FOUND) return ERROR_SUCCESS;
        if (status != ERROR_SUCCESS) return status;
        if (bytes > 1024 * 1024 || bytes % sizeof(wchar_t)) return ERROR_INVALID_DATA;
        std::vector<wchar_t> data(bytes / sizeof(wchar_t) + 2);
        status = read(data.data());
        if (status != ERROR_SUCCESS) return status;
        for (auto line = data.data(); *line; line += wcslen(line) + 1)
        {
            if (*line == L'P') preferred = line + 1;
            else
            {
                wchar_t* end{};
                auto percent = wcstol(line, &end, 10);
                if (percent < 1 || percent > 100 || *end != L':' || !end[1]) return ERROR_INVALID_DATA;
                thresholds[end + 1] = static_cast<int>(percent);
            }
        }
        return ERROR_SUCCESS;
    }

    LSTATUS Save() const
    {
        auto data = L"P" + preferred + L'\0';
        for (auto const& [id, value] : thresholds)
            if (value != 25) data += std::to_wstring(value) + L":" + id + L'\0';
        auto bytes = (data.size() + 1) * sizeof(wchar_t);
        if (bytes > 1024 * 1024) return ERROR_INVALID_DATA;
        return RegSetKeyValueW(HKEY_CURRENT_USER, preferencesKey, preferencesValue,
            REG_MULTI_SZ, data.c_str(), static_cast<DWORD>(bytes));
    }
};

struct PreferencesDialog
{
    BatteryPreferences prefs;
    std::vector<PanelRow> rows;
    int current = -1;

    void ShowThreshold(HWND dialog)
    {
        SetDlgItemInt(dialog, 1203, prefs.Threshold(rows[current].id), FALSE);
    }

    void Initialize(HWND dialog)
    {
        auto tray = GetDlgItem(dialog, 1201);
        auto devices = GetDlgItem(dialog, 1202);
        SendMessageW(tray, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"Automático (batería más baja)"));
        int choice = 0;
        for (auto const& row : rows)
        {
            auto label = reinterpret_cast<LPARAM>(row.name.c_str());
            auto index = SendMessageW(tray, CB_ADDSTRING, 0, label);
            SendMessageW(devices, CB_ADDSTRING, 0, label);
            if (row.id == prefs.preferred) choice = static_cast<int>(index);
        }
        if (!choice && !prefs.preferred.empty())
            choice = static_cast<int>(SendMessageW(tray, CB_ADDSTRING, 0,
                reinterpret_cast<LPARAM>(L"Dispositivo elegido (desconectado)")));
        SendMessageW(tray, CB_SETCURSEL, choice, 0);
        if (rows.empty())
        {
            SendMessageW(devices, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"Sin dispositivos"));
            EnableWindow(devices, FALSE);
            EnableWindow(GetDlgItem(dialog, 1203), FALSE);
            SendMessageW(devices, CB_SETCURSEL, 0, 0);
            return;
        }
        current = choice > 0 && choice <= static_cast<int>(rows.size()) ? choice - 1 : 0;
        SendMessageW(devices, CB_SETCURSEL, current, 0);
        ShowThreshold(dialog);
    }

    bool CaptureThreshold(HWND dialog)
    {
        if (current < 0) return true;
        wchar_t text[5]{};
        int length = GetDlgItemTextW(dialog, 1203, text, ARRAYSIZE(text));
        int value{};
        for (int i = 0; i < length; ++i)
        {
            if (text[i] < L'0' || text[i] > L'9') { value = 0; break; }
            value = value * 10 + (text[i] - L'0');
        }
        if (length > 3 || value < 1 || value > 100)
        {
            SendDlgItemMessageW(dialog, 1202, CB_SETCURSEL, current, 0);
            MessageBoxW(dialog, L"Introduce un porcentaje entero entre 1 y 100.", L"Batería baja", MB_ICONWARNING);
            SendMessageW(dialog, WM_NEXTDLGCTL, reinterpret_cast<WPARAM>(GetDlgItem(dialog, 1203)), TRUE);
            return false;
        }
        prefs.thresholds[rows[current].id] = value;
        return true;
    }

    static INT_PTR CALLBACK Procedure(HWND dialog, UINT message, WPARAM w, LPARAM l)
    {
        if (message == WM_INITDIALOG)
        {
            SetWindowLongPtrW(dialog, DWLP_USER, l);
            reinterpret_cast<PreferencesDialog*>(l)->Initialize(dialog);
            return TRUE;
        }
        if (message != WM_COMMAND) return FALSE;
        auto self = reinterpret_cast<PreferencesDialog*>(GetWindowLongPtrW(dialog, DWLP_USER));
        if (!self) return FALSE;
        if (LOWORD(w) == IDCANCEL) EndDialog(dialog, IDCANCEL);
        else if (LOWORD(w) == 1202 && HIWORD(w) == CBN_SELCHANGE)
        {
            auto index = SendDlgItemMessageW(dialog, 1202, CB_GETCURSEL, 0, 0);
            if (index >= 0 && index < static_cast<int>(self->rows.size()) && self->CaptureThreshold(dialog))
            {
                self->current = static_cast<int>(index);
                self->ShowThreshold(dialog);
            }
        }
        else if (LOWORD(w) == IDOK)
        {
            if (!self->CaptureThreshold(dialog)) return TRUE;
            auto choice = SendDlgItemMessageW(dialog, 1201, CB_GETCURSEL, 0, 0);
            auto updated = self->prefs;
            if (choice == 0) updated.preferred.clear();
            else if (choice > 0 && choice <= static_cast<int>(self->rows.size()))
                updated.preferred = self->rows[choice - 1].id;
            if (updated.Save() == ERROR_SUCCESS) EndDialog(dialog, IDOK);
            else MessageBoxW(dialog, L"No se pudieron guardar las preferencias.", L"Batería", MB_ICONERROR);
        }
        else return FALSE;
        return TRUE;
    }
};

bool EditPreferences(HWND owner, std::vector<PanelRow> const& rows)
{
    PreferencesDialog state;
    if (state.prefs.Load() != ERROR_SUCCESS)
    {
        MessageBoxW(owner, L"No se pudieron leer las preferencias.", L"Batería", MB_ICONERROR);
        return false;
    }
    for (auto const& row : rows)
        if (!row.id.empty()) state.rows.push_back(row);
    auto result = DialogBoxParamW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(102), owner,
        PreferencesDialog::Procedure, reinterpret_cast<LPARAM>(&state));
    if (result == -1) MessageBoxW(owner, L"No se pudo abrir la ventana de preferencias.", L"Batería", MB_ICONERROR);
    return result == IDOK;
}
