// Master 16 fanctrl: значок в трее, управление вентиляторами и окно в одном небольшом процессе.
#include <windows.h>
#include <shellapi.h>
#include "app.h"

using namespace afc;

namespace {

constexpr UINT WM_TRAY = WM_APP + 10, WM_OPEN = WM_APP + 11;
constexpr UINT_PTR TimerId = 1;
const wchar_t* HostClass = L"AorusFanControl.Host";

App app;
HWND host = nullptr;
NOTIFYICONDATAW icon{};
UINT taskbarCreated = 0;
ULONGLONG last = 0;
std::string shownFault;

// ---------------------------------------------------------------- значок в трее
void Tooltip() {
    std::wstring mode = app.paused ? app.T(L"Пауза", L"Paused") : app.Active() ? app.Name(*app.Active()) : app.T(L"Стоковый", L"Stock");
    std::wstring tip = app.title + L"\n" + mode;
    if (app.Active() && !app.paused && app.status.telemetry) {
        const Telemetry& t = *app.status.telemetry;
        tip += L"\nCPU " + std::to_wstring(t.cpu) + L"°C";
        if (t.gpu > 0) tip += L" · GPU " + std::to_wstring(t.gpu) + L"°C";
    }
    if (tip.size() > 127) tip.resize(127);
    if (tip == icon.szTip) return;
    wcscpy(icon.szTip, tip.c_str());
    icon.uFlags = NIF_TIP;
    Shell_NotifyIconW(NIM_MODIFY, &icon);
}

void AddIcon() {
    icon.uFlags = NIF_ICON | NIF_MESSAGE | NIF_TIP;
    Shell_NotifyIconW(NIM_ADD, &icon);
}

void Balloon(const std::wstring& title, const std::wstring& text) {
    NOTIFYICONDATAW n = icon;
    n.uFlags = NIF_INFO;
    n.dwInfoFlags = NIIF_WARNING;
    wcsncpy(n.szInfoTitle, title.c_str(), 63);
    wcsncpy(n.szInfo, text.c_str(), 255);
    Shell_NotifyIconW(NIM_MODIFY, &n);
}

// ---------------------------------------------------------------- опрос и управление
void Tick() {
    bool open = WindowVisible(), controlling = app.Active() && !app.paused;
    // С открытым окном — раз в секунду, в фоне с профилем — раз в 2 с.
    // В стоковом режиме без окна датчики не читаются вообще.
    SetTimer(host, TimerId, open ? 1000 : controlling ? 2000 : 5000, nullptr);
    ULONGLONG now = GetTickCount64();
    if (app.suspended || (!open && !controlling)) {
        // Окна нет и управлять нечем: драйверная библиотека видеокарты не нужна.
        if (!open && !controlling) app.wmi->gpu.Unload();
        last = now;
        return;
    }
    double dt = (now - last) / 1000.0;
    last = now;
    app.wmi->readRpm = open;
    app.status = app.engine->Tick(dt);
    Tooltip();
    UpdateWindow(app);
    if (app.status.fault.empty()) shownFault.clear();
    else if (app.status.fault != shownFault) {
        shownFault = app.status.fault;
        Balloon(app.T(L"Управление возвращено прошивке", L"Control returned to firmware"), app.Fault(shownFault));
    }
}

void Reapply() {
    app.status.fault.clear();
    app.status.emergency = false;
    app.engine->Apply(app.paused ? nullptr : app.Active(), app.config.safety, true);
}

void SelectFromTray(const std::string& name) {
    Config next = app.config;
    next.active = name;
    app.paused = false;
    try { Commit(app, next, true); } catch (const std::exception& ex) { Log("Error", ex.what()); }
    SyncWindow(app);
}

void Menu() {
    HMENU m = CreatePopupMenu();
    auto Item = [&](UINT id, const std::wstring& text, bool checked) {
        std::wstring safe;
        for (wchar_t c : text) { safe += c; if (c == L'&') safe += c; }
        AppendMenuW(m, MF_STRING | (checked ? MF_CHECKED : 0), id, safe.c_str());
    };
    Item(1, app.T(L"Открыть", L"Open"), false);
    AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    Item(10, app.T(L"Стоковый", L"Stock"), !app.Active());
    std::vector<std::string> names;
    for (auto& p : app.config.profiles) {
        names.push_back(p.name);
        Item(10 + (UINT)names.size(), app.Name(p), app.config.active == p.name);
    }
    AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    Item(2, app.T(L"Пауза", L"Pause"), app.paused);
    Item(3, app.T(L"Открыть журнал", L"Open log"), false);
    Item(4, app.T(L"Выход", L"Exit"), false);
    SetMenuDefaultItem(m, 1, FALSE);
    POINT at;
    GetCursorPos(&at);
    SetForegroundWindow(host);
    UINT id = TrackPopupMenu(m, TPM_RETURNCMD | TPM_NONOTIFY | TPM_RIGHTBUTTON, at.x, at.y, 0, host, nullptr);
    DestroyMenu(m);
    if (id == 1) OpenWindow(app);
    else if (id == 2) { app.paused = !app.paused; Reapply(); Tooltip(); UpdateWindow(app); RefreshNow(app); }
    else if (id == 3) {
        wchar_t dir[MAX_PATH];
        GetSystemDirectoryW(dir, MAX_PATH);
        Run(std::wstring(dir) + L"\\notepad.exe", L"\"" + LogPath() + L"\"", false);
    }
    else if (id == 4) ExitApp(app);
    else if (id == 10) SelectFromTray("");
    else if (id > 10 && id <= 10 + names.size()) SelectFromTray(names[id - 11]);
}

LRESULT Handle(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == taskbarCreated && taskbarCreated) { AddIcon(); return 0; }   // перезапустился Проводник
    switch (msg) {
    case WM_TIMER: Tick(); return 0;
    case WM_TRAY:
        if (LOWORD(lp) == WM_LBUTTONUP) OpenWindow(app);
        else if (LOWORD(lp) == WM_RBUTTONUP) Menu();
        return 0;
    case WM_OPEN: OpenWindow(app); return 0;
    case WM_POWERBROADCAST:
        if (wp == PBT_APMSUSPEND) {   // синхронно: система засыпает сразу после обработчика
            app.suspended = true;
            app.engine->ReleaseIfHeld();
            Log("Info", "Сон");
        } else if (wp == PBT_APMRESUMEAUTOMATIC) {
            app.suspended = false;
            last = GetTickCount64();
            app.wmi->DisplaysChanged();
            app.engine->Resume();
            Log("Info", "Пробуждение");
            RefreshNow(app);
        }
        return TRUE;
    case WM_DISPLAYCHANGE: app.wmi->DisplaysChanged(); break;
    case WM_QUERYENDSESSION: return TRUE;
    case WM_ENDSESSION: if (wp) app.engine->ReleaseIfHeld(); return 0;
    case WM_DESTROY: PostQuitMessage(0); return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

LRESULT CALLBACK HostProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    try { return Handle(hwnd, msg, wp, lp); }
    catch (const std::exception& ex) { Log("Error", ex.what()); return 0; }
}

// ---------------------------------------------------------------- запуск
std::string DefaultProfiles() { return Resource(2); }

// Прежние версии хранили настройки в ProgramData: при первом запуске они копируются в папку программы.
void ImportOldProfiles() {
    for (const wchar_t* name : {L"Master 16 fanctrl", L"AorusFanControl"}) {
        std::wstring old = afc::Folder(FOLDERID_ProgramData) + L"\\" + name + L"\\profiles.json";
        if (!Exists(ProfilesPath()) && Exists(old)) CopyFileW(old.c_str(), ProfilesPath().c_str(), TRUE);
    }
}

void LoadConfig() {
    try {
        if (!Exists(ProfilesPath())) WriteText(ProfilesPath(), DefaultProfiles());
        std::string text = ReadText(ProfilesPath());
        app.config = ParseConfig(text);
        // Отдельная кривая GPU больше не используется: прежний файл сохраняется один раз.
        if (text.find("\"gpuCurve\"") != std::string::npos)
            CopyFileW(ProfilesPath().c_str(), (ProfilesPath() + L".old").c_str(), TRUE);
    } catch (const std::exception& ex) {
        // Битый файл сохраняем рядом и уходим в стоковый режим.
        Log("Error", std::string("profiles.json: ") + ex.what());
        CopyFileW(ProfilesPath().c_str(), (ProfilesPath() + L".bad").c_str(), FALSE);
        app.config = Config{};
    }
}

// Сторож: если основной процесс сняли из диспетчера задач, вернуть управление прошивке.
int Guard(DWORD pid) {
    if (HANDLE p = OpenProcess(SYNCHRONIZE, FALSE, pid)) {
        WaitForSingleObject(p, INFINITE);
        CloseHandle(p);
    }
    if (!Exists(OwnedPath())) return 0;
    Log("Warning", "Сторож: основной процесс исчез, возвращаю управление прошивке");
    WmiFanController wmi;
    wmi.Release();
    return 0;
}

int Report(const std::wstring& command) {   // --probe и --soak: только чтение, результат в report.txt
    std::string out;
    try {
        WmiFanController wmi;
        auto Line = [&](const Telemetry& t) {
            out += "cpu=" + std::to_string(t.cpu) + " gpu=" + std::to_string(t.gpu) +
                   " rpm=" + std::to_string(t.cpuRpm) + "/" + std::to_string(t.gpuRpm) + "\r\n";
        };
        Line(wmi.Read());
        FanState s = wmi.ReadState();
        out += "auto=" + std::to_string(s.autoMode) + " fixed=" + std::to_string(s.fixedMode) + " step=" + std::to_string(s.step) +
               " duty=" + std::to_string(s.cpuRaw) + "/" + std::to_string(s.gpuRaw) + "\r\n";
        if (command == L"--soak") {
            for (int i = 0; i <= 3000; i++) {
                Telemetry t = wmi.Read();
                if (i % 500) continue;
                DWORD handles = 0;
                GetProcessHandleCount(GetCurrentProcess(), &handles);
                out += std::to_string(i) + ": handles=" + std::to_string(handles) + " ";
                Line(t);
            }
        }
    } catch (const std::exception& ex) {
        out += std::string("FAIL ") + ex.what() + "\r\n";
    }
    WriteText(LogDir() + L"\\report.txt", out);
    return 0;
}

int RunApp(HINSTANCE instance, bool startInTray, bool dryRun) {
    HANDLE mutex = CreateMutexW(nullptr, TRUE, L"Global\\AorusFanControl");
    DWORD error = GetLastError();
    if (!mutex) {   // например, копия запущена под другой учётной записью
        Log("Error", "Не удалось создать мьютекс, код " + std::to_string(error));
        return 1;
    }
    if (error == ERROR_ALREADY_EXISTS) {
        // Повторный запуск не создаёт вторую копию, а только открывает окно.
        if (!startInTray)
            if (HWND other = FindWindowW(HostClass, nullptr)) {
                AllowSetForegroundWindow(ASFW_ANY);
                PostMessageW(other, WM_OPEN, 0, 0);
            }
        return 0;
    }

    WmiFanController wmi;
    app.wmi = &wmi;
    app.title = ModelTitle();
    // Прошлый запуск оборвался, не вернув управление: сначала возвращаем.
    if (Exists(OwnedPath())) { Log("Warning", "Незавершённый захват управления — возвращаю прошивке"); wmi.Release(); }
    Run(ExePath(), L"--guard " + std::to_wstring(GetCurrentProcessId()), false);

    ImportOldProfiles();
    LoadConfig();
    try { autostart::Repair(); }
    catch (const std::exception& ex) { Log("Error", std::string("Автозапуск: ") + ex.what()); }
    app.SetLanguage();
    DryRunController dry(wmi, [](const std::string& m) { Log("Info", m); });
    FanEngine engine(dryRun ? static_cast<IFanController&>(dry) : wmi, LogEngine);
    app.engine = &engine;
    Reapply();

    WNDCLASSW wc{};
    wc.lpfnWndProc = HostProc;
    wc.hInstance = instance;
    wc.lpszClassName = HostClass;
    RegisterClassW(&wc);
    taskbarCreated = RegisterWindowMessageW(L"TaskbarCreated");
    // Обычное скрытое окно, а не message-only: иначе не придут сообщения о сне и выключении.
    host = CreateWindowExW(0, HostClass, L"Master 16 fanctrl", WS_OVERLAPPED, 0, 0, 0, 0, nullptr, nullptr, instance, nullptr);
    ChangeWindowMessageFilterEx(host, taskbarCreated, MSGFLT_ALLOW, nullptr);
    ChangeWindowMessageFilterEx(host, WM_OPEN, MSGFLT_ALLOW, nullptr);

    icon.cbSize = sizeof icon;
    icon.hWnd = host;
    icon.uID = 1;
    icon.uCallbackMessage = WM_TRAY;
    icon.hIcon = (HICON)LoadImageW(instance, MAKEINTRESOURCEW(1), IMAGE_ICON,
                                   GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON), 0);
    wcscpy(icon.szTip, L"Master 16 fanctrl");
    AddIcon();
    Tooltip();

    last = GetTickCount64();
    SetTimer(host, TimerId, 1000, nullptr);
    Log("Info", "Запущено");
    if (!startInTray) OpenWindow(app);

    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        if (IsWindowMessage(msg)) continue;
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    engine.ReleaseIfHeld();
    Shell_NotifyIconW(NIM_DELETE, &icon);
    DestroyIcon(icon.hIcon);
    Log("Info", "Выход");
    app.engine = nullptr;
    app.wmi = nullptr;
    CloseHandle(mutex);
    return 0;
}

}  // namespace

namespace afc {

void Commit(App& a, const Config& next, bool reapply) {
    Config checked = next;
    Validate(checked);
    bool modeChanged = checked.active != a.config.active;
    a.config = checked;
    a.SetLanguage();
    if (!a.preview) {
        try { WriteText(ProfilesPath(), SerializeConfig(a.config)); }
        catch (const std::exception& ex) { Log("Error", std::string("Не удалось сохранить профили: ") + ex.what()); }
    }
    if (modeChanged) Log("Info", "Режим: " + (a.config.active.empty() ? std::string("Стоковый") : a.config.active));
    if (reapply) Reapply();
    Tooltip();
    RefreshNow(a);
}

void RefreshNow(App&) {   // отложенно: не вызывать ядро изнутри обработчиков окна
    if (host) SetTimer(host, TimerId, 50, nullptr);
}

void ExitApp(App&) {
    CloseWindow(true);
    DestroyWindow(host);
}

}  // namespace afc

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR, int) {
    int argc = 0;
    wchar_t** argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    std::wstring command = argc > 1 ? argv[1] : L"";
    std::wstring value = argc > 2 ? argv[2] : L"";
    LocalFree(argv);

    if (command == L"--preview") {
        app.preview = true;
        app.config = ParseConfig(DefaultProfiles());
        return RenderPreview(app, value) ? 0 : 1;
    }

    // MTA: синхронные вызовы WMI не прокачивают очередь сообщений и не входят повторно в окно.
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    CoInitializeSecurity(nullptr, -1, nullptr, nullptr, RPC_C_AUTHN_LEVEL_DEFAULT, RPC_C_IMP_LEVEL_IMPERSONATE, nullptr, EOAC_NONE, nullptr);
    for (const std::wstring* dir : {&DataDir(), &LogDir()}) CreateDirectoryW(dir->c_str(), nullptr);
    int code = 1;
    try {
        if (command == L"--guard") code = Guard(wcstoul(value.c_str(), nullptr, 10));
        else if (command == L"--release") { WmiFanController wmi; wmi.Release(); code = 0; }
        else if (command == L"--probe" || command == L"--soak") code = Report(command);
        else code = RunApp(instance, command == L"--tray", command == L"--dry-run");
    } catch (const std::exception& ex) {
        Log("Error", ex.what());
        if (command.empty()) MessageBoxW(nullptr, Wide(ex.what()).c_str(), L"Master 16 fanctrl", MB_ICONERROR);
    }
    CoUninitialize();
    return code;
}
