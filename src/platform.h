// Всё, что касается Windows и железа: пути, журнал, WMI, датчик видеокарты, автозапуск.
#pragma once
#include <windows.h>
#include <shlobj.h>
#include <wbemidl.h>
#include <cfgmgr32.h>
#include <fstream>
#include <memory>
#include <sstream>
#include "core.h"

namespace afc {

// ---------------------------------------------------------------- строки, файлы, журнал
inline std::wstring Wide(const std::string& s) {
    int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), nullptr, 0);
    std::wstring w(n, 0);
    MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), w.data(), n);
    return w;
}
inline std::string Narrow(const std::wstring& w) {
    int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), nullptr, 0, nullptr, nullptr);
    std::string s(n, 0);
    WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), s.data(), n, nullptr, nullptr);
    return s;
}

inline std::wstring Folder(const KNOWNFOLDERID& id) {
    PWSTR p = nullptr;
    std::wstring r;
    if (SUCCEEDED(SHGetKnownFolderPath(id, 0, nullptr, &p))) r = p;
    CoTaskMemFree(p);
    return r;
}
inline std::wstring ExePath() {
    wchar_t b[MAX_PATH * 4];
    DWORD n = GetModuleFileNameW(nullptr, b, MAX_PATH * 4);
    return std::wstring(b, n);
}
// Программа переносная: все её файлы лежат в подпапках рядом с exe.
inline const std::wstring& AppDir() { static const std::wstring p = ExePath().substr(0, ExePath().find_last_of(L'\\')); return p; }
inline const std::wstring& DataDir() { static const std::wstring p = AppDir() + L"\\data"; return p; }   // настройки и состояние
inline const std::wstring& LogDir() { static const std::wstring p = AppDir() + L"\\logs"; return p; }    // журнал и отчёты
inline const std::wstring& HelpDir() { static const std::wstring p = AppDir() + L"\\help"; return p; }   // страница справки и снимки
inline const std::wstring& ProfilesPath() { static const std::wstring p = DataDir() + L"\\profiles.json"; return p; }
inline const std::wstring& OwnedPath() { static const std::wstring p = DataDir() + L"\\owned.json"; return p; }   // пока файл есть, управление захвачено нами
inline const std::wstring& LogPath() { static const std::wstring p = LogDir() + L"\\app.log"; return p; }
// Содержимое RCDATA из самого exe.
inline std::string Resource(int id) {
    HRSRC r = FindResourceW(nullptr, MAKEINTRESOURCEW(id), RT_RCDATA);
    if (!r) return "";
    return std::string((const char*)LockResource(LoadResource(nullptr, r)), SizeofResource(nullptr, r));
}

inline bool Exists(const std::wstring& p) { return GetFileAttributesW(p.c_str()) != INVALID_FILE_ATTRIBUTES; }

inline std::string ReadText(const std::wstring& path) {
    HANDLE f = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
    if (f == INVALID_HANDLE_VALUE) throw std::runtime_error("не удалось открыть файл");
    std::string s;
    char buf[4096];
    DWORD n;
    while (ReadFile(f, buf, sizeof buf, &n, nullptr) && n && s.size() < (1 << 20)) s.append(buf, n);
    CloseHandle(f);
    return s;
}

inline void WriteText(const std::wstring& path, const std::string& text) {   // через временный файл
    std::wstring tmp = path + L".tmp";
    HANDLE f = CreateFileW(tmp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, 0, nullptr);
    if (f == INVALID_HANDLE_VALUE) throw std::runtime_error("не удалось записать файл");
    DWORD n = 0;
    bool ok = WriteFile(f, text.data(), (DWORD)text.size(), &n, nullptr) && n == text.size();
    CloseHandle(f);
    if (!ok || !MoveFileExW(tmp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING)) throw std::runtime_error("не удалось записать файл");
}

// Пишутся только важные события; повторы подряд пропускаются, файл не растёт выше 100 КБ.
inline void Log(const char* level, const std::string& msg) {
    static std::string previous;
    std::string key = std::string(level) + "|" + msg;
    if (key == previous) return;
    previous = key;
    WIN32_FILE_ATTRIBUTE_DATA a;
    if (GetFileAttributesExW(LogPath().c_str(), GetFileExInfoStandard, &a) && a.nFileSizeLow > 100000)
        MoveFileExW(LogPath().c_str(), (LogPath() + L".1").c_str(), MOVEFILE_REPLACE_EXISTING);
    SYSTEMTIME t;
    GetLocalTime(&t);
    char head[64];
    snprintf(head, sizeof head, "%04d-%02d-%02d %02d:%02d:%02d [%s] ", t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond, level);
    std::string line = head + msg + "\r\n";
    HANDLE f = CreateFileW(LogPath().c_str(), FILE_APPEND_DATA, FILE_SHARE_READ, nullptr, OPEN_ALWAYS, 0, nullptr);
    if (f == INVALID_HANDLE_VALUE) return;
    DWORD n;
    WriteFile(f, line.data(), (DWORD)line.size(), &n, nullptr);
    CloseHandle(f);
}
// Из сообщений ядра на диск идут только ошибки и предупреждения.
inline void LogEngine(const std::string& m) {
    auto Starts = [&](const char* s) { return m.rfind(s, 0) == 0; };
    if (Starts("ОШИБКА") || Starts("ОТКАЗ")) Log("Error", m);
    else if (Starts("Ошибка") || Starts("АВАРИЙНЫЙ") || Starts("Расхождение") || Starts("Режим")) Log("Warning", m);
}

// ---------------------------------------------------------------- видеокарта
enum class GpuState { Active, Idle, Asleep, Unavailable };

// Температура NVIDIA через nvapi64.dll из драйвера (занимает в несколько раз меньше памяти, чем nvml.dll).
// В гибридном режиме спящую карту не будит, а простаивающую на 15 с оставляет в покое, чтобы она могла уснуть.
class GpuSensor {
    struct Thermal { unsigned version, count; struct { int controller, minT, maxT, current, target; } sensor[3]; };
    struct Load { unsigned version, flags; struct { unsigned present, percent; } domain[8]; };
    using Fn0 = int (*)();
    HMODULE dll = nullptr;
    Fn0 init = nullptr, unload = nullptr;
    int (*enumerate)(void**, int*) = nullptr;
    int (*thermal)(void*, int, Thermal*) = nullptr;
    int (*load)(void*, Load*) = nullptr;
    bool ready = false;
    void* device = nullptr;
    int idleReads = 0, last = 0;
    ULONGLONG restUntil = 0;

    bool Open() {
        if (ready) return true;
        if (!dll) {
            dll = LoadLibraryExW(L"nvapi64.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
            if (!dll) return false;
            auto query = reinterpret_cast<void* (*)(unsigned)>(GetProcAddress(dll, "nvapi_QueryInterface"));
            if (!query) return false;
            // Номера функций из открытого NVAPI SDK (nvapi_interface.h).
            auto Proc = [&](auto& fn, unsigned id) { fn = reinterpret_cast<std::remove_reference_t<decltype(fn)>>(query(id)); };
            Proc(init, 0x0150E828); Proc(unload, 0xD22BDD7E); Proc(enumerate, 0xE5AC921F);
            Proc(thermal, 0xE3640A56); Proc(load, 0x60DED2ED);
        }
        if (!init || !unload || !enumerate || !thermal || !load || init() != 0) return false;
        ready = true;
        void* list[64];
        int count = 0;
        if (enumerate(list, &count) != 0 || count < 1) { Close(); return false; }
        device = list[0];
        return true;
    }
    void Close() { if (ready) { ready = false; unload(); } }

    // Узел видеокарты ищется один раз; дальше спрашивается только состояние питания.
    DEVINST node = 0;
    bool FindNode() {
        const wchar_t* display = L"{4d36e968-e325-11ce-bfc1-08002be10318}";
        wchar_t list[4096];
        if (CM_Get_Device_ID_ListW(display, list, 4096, CM_GETIDLIST_FILTER_CLASS | CM_GETIDLIST_FILTER_PRESENT) != CR_SUCCESS) return false;
        for (wchar_t* id = list; *id; id += wcslen(id) + 1) {
            if (_wcsnicmp(id, L"PCI\\VEN_10DE", 12) != 0) continue;
            if (CM_Locate_DevNodeW(&node, id, 0) == CR_SUCCESS) return true;
        }
        node = 0;
        return false;
    }
    bool PoweredOff() {
        if (!node && !FindNode()) return false;
        CM_POWER_DATA data{};
        ULONG size = sizeof data, type = 0;
        if (CM_Get_DevNode_Registry_PropertyW(node, CM_DRP_DEVICE_POWER_DATA, &type, &data, &size, 0) != CR_SUCCESS) {
            node = 0;   // устройство переустановили: в следующий раз найти заново
            return false;
        }
        return data.PD_MostRecentPowerState > PowerDeviceD0;
    }

public:
    GpuState state = GpuState::Unavailable;

    // °C или 0, если карта спит или недоступна.
    int Temperature(bool discreteOnly) {
        if (!discreteOnly && GetTickCount64() < restUntil) { state = GpuState::Idle; return last; }
        if (!discreteOnly && PoweredOff()) { Close(); state = GpuState::Asleep; return last = 0; }
        Thermal t{};
        t.version = sizeof t | (2 << 16);
        if (!Open() || thermal(device, 15 /* все датчики */, &t) != 0 || t.count < 1) { Close(); state = GpuState::Unavailable; return 0; }
        state = GpuState::Active;
        last = t.sensor[0].current;
        Load u{};
        u.version = sizeof u | (1 << 16);
        idleReads = load(device, &u) == 0 && u.domain[0].present && u.domain[0].percent == 0 ? idleReads + 1 : 0;
        if (!discreteOnly && idleReads >= 10) { idleReads = 0; restUntil = GetTickCount64() + 15000; Close(); }
        return last;
    }
    // Выгрузить библиотеку целиком, когда датчик никому не нужен; при следующем чтении загрузится снова.
    void Unload() {
        Close();
        if (dll) { FreeLibrary(dll); dll = nullptr; init = nullptr; }
    }
    ~GpuSensor() { Unload(); }
};

// Экран подключён только к NVIDIA (переключатель MUX или «только дискретная» в BIOS).
inline bool DiscreteOnly() {
    bool nvidia = false, other = false;
    DISPLAY_DEVICEW d{};
    d.cb = sizeof d;
    for (DWORD i = 0; EnumDisplayDevicesW(nullptr, i, &d, 0); i++) {
        if (!(d.StateFlags & DISPLAY_DEVICE_ATTACHED_TO_DESKTOP)) continue;
        std::wstring s = d.DeviceString;
        if (s.find(L"NVIDIA") != s.npos) nvidia = true;
        else if (s.find(L"Intel") != s.npos || s.find(L"AMD") != s.npos) other = true;
    }
    return nvidia && !other;
}

// «AORUS MASTER 16 BZH» (BYH, BXH) из сведений BIOS.
inline std::wstring ModelTitle() {
    wchar_t b[128] = L"";
    DWORD n = sizeof b;
    RegGetValueW(HKEY_LOCAL_MACHINE, L"HARDWARE\\DESCRIPTION\\System\\BIOS", L"SystemProductName", RRF_RT_REG_SZ, nullptr, b, &n);
    std::wstring p = b;
    std::wstring up = p;
    CharUpperBuffW(up.data(), (DWORD)up.size());
    if (up.find(L"MASTER 16") != up.npos)
        for (const wchar_t* v : {L"BZH", L"BYH", L"BXH"})
            if (up.find(v) != up.npos) return std::wstring(L"AORUS MASTER 16 ") + v;
    return p.empty() ? L"Master 16 fanctrl" : p;
}

// ---------------------------------------------------------------- WMI
struct Bstr {
    BSTR s;
    Bstr(const wchar_t* w) : s(SysAllocString(w)) {}
    ~Bstr() { SysFreeString(s); }
    Bstr(const Bstr&) = delete;
    Bstr& operator=(const Bstr&) = delete;
    operator BSTR() const { return s; }
};
template <class T> struct Com {
    T* p = nullptr;
    ~Com() { if (p) p->Release(); }
    T* operator->() const { return p; }
};

// ACPI-WMI (root\WMI, GB_WMIACPI_Get/Set) — тот же интерфейс, что у Gigabyte Control Center.
// Софт Gigabyte не нужен: если его описания классов нет, регистрируется своё из ресурсов exe.
// Прямой записи в порты EC и своих драйверов нет.
class WmiFanController : public IFanController {
    Com<IWbemServices> svc;
    Com<IWbemClassObject> setClass;
    std::wstring getPath, setPath;
    // Строки для WMI создаются один раз, а не на каждый вызов.
    std::unique_ptr<Bstr> getObject, setObject, data;
    std::vector<std::pair<const wchar_t*, std::unique_ptr<Bstr>>> names;
    bool sharedDuty = false;   // мощность GPU совпадает с CPU — отдельно не читаем
    bool discrete = false;
    ULONGLONG discreteUntil = 0;

    BSTR Name(const wchar_t* method) {
        for (auto& n : names)
            if (wcscmp(n.first, method) == 0) return *n.second;
        names.emplace_back(method, std::make_unique<Bstr>(method));   // только строковые литералы
        return *names.back().second;
    }

    static void Ok(HRESULT hr, const char* what) {
        if (FAILED(hr)) {
            char b[160];
            snprintf(b, sizeof b, "WMI: %s, код 0x%08lX", what, (unsigned long)hr);
            throw std::runtime_error(b);
        }
    }

    bool HasClass(const wchar_t* cls) {
        Com<IWbemClassObject> c;
        return SUCCEEDED(svc->GetObject(Bstr(cls), 0, nullptr, &c.p, nullptr));
    }

    // Компиляция MOF прямо из памяти: на диске нет файла, который можно было бы подменить.
    static void RegisterClasses() {
        std::string mof = Resource(3);
        if (mof.empty()) throw std::runtime_error("WMI: в программе нет описания классов");
        Com<IMofCompiler> compiler;
        Ok(CoCreateInstance(CLSID_MofCompiler, nullptr, CLSCTX_INPROC_SERVER, IID_IMofCompiler, (void**)&compiler.p), "компилятор MOF");
        WBEM_COMPILE_STATUS_INFO info{};
        HRESULT hr = compiler->CompileBuffer((long)mof.size(), (BYTE*)&mof[0], nullptr, nullptr, nullptr, nullptr, 0, 0, 0, &info);
        // Ошибка разбора возвращается как WBEM_S_FALSE, поэтому нужна проверка именно на S_OK.
        if (hr != S_OK) Ok(FAILED(info.hRes) ? info.hRes : E_FAIL, "регистрация классов");
    }

    std::wstring InstancePath(const wchar_t* cls) {
        Com<IEnumWbemClassObject> en;
        Ok(svc->CreateInstanceEnum(Bstr(cls), WBEM_FLAG_FORWARD_ONLY | WBEM_FLAG_RETURN_IMMEDIATELY, nullptr, &en.p), "нет класса");
        Com<IWbemClassObject> obj;
        ULONG n = 0;
        HRESULT hr = en->Next(10000, 1, &obj.p, &n);
        if (FAILED(hr) || !n) throw std::runtime_error("WMI-интерфейс вентиляторов не найден: это не ноутбук Gigabyte или нет прав администратора");
        VARIANT v;
        VariantInit(&v);
        Ok(obj->Get(L"__PATH", 0, &v, nullptr, nullptr), "нет пути");
        std::wstring r = v.bstrVal;
        VariantClear(&v);
        return r;
    }

    int Get(const wchar_t* method) {
        Com<IWbemClassObject> out;
        Ok(svc->ExecMethod(*getObject, Name(method), 0, nullptr, nullptr, &out.p, nullptr), "чтение");
        VARIANT v;
        VariantInit(&v);
        Ok(out->Get(*data, 0, &v, nullptr, nullptr), "нет Data");
        HRESULT hr = VariantChangeType(&v, &v, 0, VT_I4);
        int r = v.lVal;
        VariantClear(&v);
        Ok(hr, "тип Data");
        return r;
    }

    void Set(const wchar_t* method, BYTE value) {
        Com<IWbemClassObject> signature, in, out;
        Ok(setClass->GetMethod(method, 0, &signature.p, nullptr), "нет метода");
        if (!signature.p) throw std::runtime_error("WMI: нет параметров метода");
        Ok(signature->SpawnInstance(0, &in.p), "параметры");
        VARIANT v;
        VariantInit(&v);
        v.vt = VT_UI1;
        v.bVal = value;
        Ok(in->Put(*data, 0, &v, 0), "параметр Data");
        Ok(svc->ExecMethod(*setObject, Name(method), 0, nullptr, in.p, &out.p, nullptr), "запись");
    }

public:
    GpuSensor gpu;
    bool readRpm = true;   // в фоне обороты не нужны

    WmiFanController() {
        Com<IWbemLocator> locator;
        Ok(CoCreateInstance(CLSID_WbemLocator, nullptr, CLSCTX_INPROC_SERVER, IID_IWbemLocator, (void**)&locator.p), "запуск");
        Ok(locator->ConnectServer(Bstr(L"ROOT\\WMI"), nullptr, nullptr, nullptr, 0, nullptr, nullptr, &svc.p), "подключение");
        Ok(CoSetProxyBlanket(svc.p, RPC_C_AUTHN_WINNT, RPC_C_AUTHZ_NONE, nullptr, RPC_C_AUTHN_LEVEL_CALL, RPC_C_IMP_LEVEL_IMPERSONATE, nullptr, EOAC_NONE), "права");
        const wchar_t *getName = L"GB_WMIACPI_Get", *setName = L"GB_WMIACPI_Set";
        if (!HasClass(getName) || !HasClass(setName)) {
            getName = L"AorusFan_Get";
            setName = L"AorusFan_Set";
            if (!HasClass(getName) || !HasClass(setName)) RegisterClasses();
        }
        getPath = InstancePath(getName);
        setPath = InstancePath(setName);
        getObject = std::make_unique<Bstr>(getPath.c_str());
        setObject = std::make_unique<Bstr>(setPath.c_str());
        data = std::make_unique<Bstr>(L"Data");
        Ok(svc->GetObject(Bstr(setName), 0, nullptr, &setClass.p, nullptr), "класс Set");
    }

    void DisplaysChanged() { discreteUntil = 0; }   // монитор или MUX переключили, ноутбук проснулся

    // getGpuTemp1 на AM6H всегда отдаёт 38, поэтому температура GPU берётся из драйвера NVIDIA.
    Telemetry Read() override {
        Telemetry t;
        t.cpu = Get(L"getCpuTemp");
        if (GetTickCount64() >= discreteUntil) { discrete = DiscreteOnly(); discreteUntil = GetTickCount64() + 30000; }
        t.gpu = gpu.Temperature(discrete);
        if (readRpm) { t.cpuRpm = SwapRpm(Get(L"getRpm1")); t.gpuRpm = SwapRpm(Get(L"getRpm2")); }
        return t;
    }

    FanState ReadState() override {
        return {Get(L"GetAutoFanStatus") != 0, Get(L"GetFixedFanStatus") != 0, Get(L"GetStepFanStatus") != 0,
                Get(L"GetCPUFanDuty"), Get(L"GetGPUFanDuty")};
    }

    // Для проверки раз в 10 с: без режима Step, а мощность GPU — только пока не убедились, что она общая.
    FanState ReadControl() override {
        FanState s;
        s.autoMode = Get(L"GetAutoFanStatus") != 0;
        s.fixedMode = Get(L"GetFixedFanStatus") != 0;
        s.cpuRaw = Get(L"GetCPUFanDuty");
        s.gpuRaw = sharedDuty ? s.cpuRaw : Get(L"GetGPUFanDuty");
        if (s.fixedMode && s.gpuRaw == s.cpuRaw) sharedDuty = true;
        return s;
    }

    // SetFixedFanSpeed задаёт скорость обоих вентиляторов; SetGPUFanDuty на AM6H ничего не меняет.
    void SetDuty(int percent, const FanState* known = nullptr) override {
        BYTE raw = (BYTE)ToRaw(percent);
        bool isFixed = known ? known->fixedMode : Get(L"GetFixedFanStatus") != 0;
        if (!Exists(OwnedPath())) {
            // Запоминаем прежний режим, чтобы вернуть именно его.
            FanState s = known ? *known : ReadState();
            bool a = s.fixedMode || s.autoMode, step = !s.fixedMode && s.step;
            WriteText(OwnedPath(), std::string("{\"Auto\":") + (a ? "true" : "false") + ",\"Step\":" + (step ? "true" : "false") + "}");
        }
        Set(L"SetFixedFanSpeed", raw);   // сначала скорость, потом флаг: иначе на мгновение действует старое значение
        if (!isFixed || (known ? known->autoMode : Get(L"GetAutoFanStatus") != 0)) {
            Set(L"SetAutoFanStatus", 0);
            Set(L"SetStepFanStatus", 0);
            Set(L"SetFixedFanStatus", 1);
            Set(L"SetFixedFanSpeed", raw);
        }
    }

    void Release() override {
        bool autoMode = true, step = false;
        try {
            if (Exists(OwnedPath())) {
                std::string text = ReadText(OwnedPath());
                JsonReader r(text);
                Json j = r.Value();
                if (const Json* a = j.Get("auto")) autoMode = a->num != 0;
                if (const Json* s = j.Get("step")) step = s->num != 0;
            }
        } catch (const std::exception&) { /* повреждённый файл → авторежим */ }
        Set(L"SetFixedFanStatus", 0);
        Set(L"SetStepFanStatus", step ? 1 : 0);
        Set(L"SetAutoFanStatus", autoMode ? 1 : 0);
        if (Get(L"GetFixedFanStatus") != 0) throw std::runtime_error("фиксированный режим не выключился");
        DeleteFileW(OwnedPath().c_str());
    }
};

// ---------------------------------------------------------------- процессы и автозапуск
// Запуск без окна; возвращает код завершения (или 0, если не ждали).
inline DWORD Run(const std::wstring& exe, const std::wstring& args, bool wait) {
    std::wstring cmd = L"\"" + exe + L"\" " + args;
    STARTUPINFOW si{};
    si.cb = sizeof si;
    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(exe.c_str(), cmd.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) return (DWORD)-1;
    DWORD code = 0;
    if (wait) { WaitForSingleObject(pi.hProcess, 30000); GetExitCodeProcess(pi.hProcess, &code); }
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return code;
}

// Задача планировщика с наивысшими правами (без запроса UAC при входе). Запускает exe там, где он лежит.
// Путь запоминается в data: если папку перенесли, задача перерегистрируется при следующем запуске.
namespace autostart {
    inline std::wstring Schtasks() { wchar_t b[MAX_PATH]; GetSystemDirectoryW(b, MAX_PATH); return std::wstring(b) + L"\\schtasks.exe"; }
    inline std::wstring Mark() { return DataDir() + L"\\autostart.path"; }
    inline std::string Bytes(const std::wstring& s) { return std::string((const char*)s.data(), s.size() * 2); }
    inline bool IsEnabled() { return Run(Schtasks(), L"/Query /TN \"Master 16 fanctrl\"", true) == 0; }

    inline std::wstring Xml(const std::wstring& s) {
        std::wstring o;
        for (wchar_t c : s) { if (c == L'&') o += L"&amp;"; else if (c == L'<') o += L"&lt;"; else if (c == L'>') o += L"&gt;"; else o += c; }
        return o;
    }

    inline void Enable() {
        std::wstring target = ExePath();
        wchar_t domain[256] = L"", user[256] = L"";
        DWORD n = 256;
        GetEnvironmentVariableW(L"USERDOMAIN", domain, n);
        GetUserNameW(user, &n);
        std::wstring who = Xml(std::wstring(domain) + L"\\" + user);
        std::wstring xml = L"<?xml version=\"1.0\" encoding=\"UTF-16\"?>\r\n"
            L"<Task version=\"1.3\" xmlns=\"http://schemas.microsoft.com/windows/2004/02/mit/task\">"
            L"<Triggers><LogonTrigger><UserId>" + who + L"</UserId></LogonTrigger></Triggers>"
            L"<Principals><Principal id=\"Author\"><UserId>" + who + L"</UserId><LogonType>InteractiveToken</LogonType><RunLevel>HighestAvailable</RunLevel></Principal></Principals>"
            L"<Settings><MultipleInstancesPolicy>IgnoreNew</MultipleInstancesPolicy><DisallowStartIfOnBatteries>false</DisallowStartIfOnBatteries>"
            L"<StopIfGoingOnBatteries>false</StopIfGoingOnBatteries><ExecutionTimeLimit>PT0S</ExecutionTimeLimit></Settings>"
            L"<Actions Context=\"Author\"><Exec><Command>" + Xml(target) + L"</Command><Arguments>--tray</Arguments></Exec></Actions></Task>";
        std::wstring file = DataDir() + L"\\task.xml";   // временный файл, удаляется сразу
        std::string bytes = "\xFF\xFE" + std::string((const char*)xml.data(), xml.size() * 2);
        WriteText(file, bytes);
        DWORD code = Run(Schtasks(), L"/Create /TN \"Master 16 fanctrl\" /XML \"" + file + L"\" /F", true);
        DeleteFileW(file.c_str());
        if (code != 0) throw std::runtime_error("планировщик задач отклонил задачу");
        WriteText(Mark(), Bytes(target));
    }

    inline void Disable() {
        if (Run(Schtasks(), L"/Delete /TN \"Master 16 fanctrl\" /F", true) != 0) throw std::runtime_error("не удалось удалить задачу");
        DeleteFileW(Mark().c_str());
    }

    // Папку с программой перенесли: прежнего exe нет, а задача всё ещё указывает на него.
    inline void Repair() {
        if (!Exists(Mark())) return;
        std::string raw = ReadText(Mark());
        std::wstring old((const wchar_t*)raw.data(), raw.size() / 2);
        if (!Exists(old) && IsEnabled()) Enable();
    }
}

}  // namespace afc
