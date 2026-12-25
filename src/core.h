// Ядро: настройки, кривые и управление. Не зависит от Windows и проверяется тестами.
#pragma once
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <map>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

namespace afc {

// ---------------------------------------------------------------- модель
struct Point {
    int t, d;   // температура °C → мощность %
    bool operator==(const Point& o) const { return t == o.t && d == o.d; }
};
using CurveT = std::vector<Point>;

struct Profile {
    std::string name;            // UTF-8
    std::string preset;          // "quiet" / "gaming": название переводится вместе с интерфейсом
    CurveT cpu;                  // одна кривая: берётся от самой горячей из температур CPU и GPU
    int hysteresis = 2;
};

struct Safety {
    int minDuty = 25, cpuEmergency = 90, gpuEmergency = 85, rampUp = 10, rampDown = 5;
};

struct Config {
    static constexpr int MaxProfiles = 5, MaxName = 32;
    std::string language;        // "ru", "en" или пусто (по языку Windows)
    std::string active;          // пусто = «Стоковый»
    Safety safety;
    std::vector<Profile> profiles;
    int Find(const std::string& name) const {
        for (size_t i = 0; i < profiles.size(); i++)
            if (profiles[i].name == name) return (int)i;
        return -1;
    }
};

// ---------------------------------------------------------------- JSON
struct Json {
    enum Type { Null, Bool, Num, Str, Arr, Obj } type = Null;
    double num = 0;
    std::string str;
    std::vector<Json> arr;
    std::map<std::string, Json> obj;   // ключи в нижнем регистре
    const Json* Get(std::string key) const {
        for (auto& c : key) c = (char)tolower((unsigned char)c);
        auto it = obj.find(key);
        return it == obj.end() || it->second.type == Null ? nullptr : &it->second;
    }
};

class JsonReader {
    const char* p; const char* end; int depth = 0;
    [[noreturn]] static void Fail() { throw std::runtime_error("ошибка в JSON"); }
    void Skip() {
        for (;;) {
            while (p < end && (*p == ' ' || *p == '\n' || *p == '\r' || *p == '\t')) p++;
            if (p + 1 < end && p[0] == '/' && p[1] == '/') { while (p < end && *p != '\n') p++; continue; }
            if (p + 1 < end && p[0] == '/' && p[1] == '*') {
                p += 2;
                while (p + 1 < end && !(p[0] == '*' && p[1] == '/')) p++;
                p = p + 1 < end ? p + 2 : end;
                continue;
            }
            return;
        }
    }
    char Peek() { Skip(); if (p >= end) Fail(); return *p; }
    unsigned Hex4() {
        unsigned v = 0;
        for (int i = 0; i < 4; i++) {
            if (p >= end) Fail();
            char c = *p++;
            v = v * 16 + (c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : (Fail(), 0));
        }
        return v;
    }
    static void Utf8(std::string& s, unsigned c) {
        if (c < 0x80) s += (char)c;
        else if (c < 0x800) { s += (char)(0xC0 | c >> 6); s += (char)(0x80 | (c & 63)); }
        else if (c < 0x10000) { s += (char)(0xE0 | c >> 12); s += (char)(0x80 | (c >> 6 & 63)); s += (char)(0x80 | (c & 63)); }
        else { s += (char)(0xF0 | c >> 18); s += (char)(0x80 | (c >> 12 & 63)); s += (char)(0x80 | (c >> 6 & 63)); s += (char)(0x80 | (c & 63)); }
    }
    std::string String() {
        if (Peek() != '"') Fail();
        p++;
        std::string s;
        while (p < end && *p != '"') {
            if (*p != '\\') { s += *p++; continue; }
            if (++p >= end) Fail();
            char e = *p++;
            if (e == 'n') s += '\n'; else if (e == 't') s += '\t'; else if (e == 'r') s += '\r';
            else if (e == 'u') {
                unsigned c = Hex4();
                if (c >= 0xD800 && c < 0xDC00 && p + 1 < end && p[0] == '\\' && p[1] == 'u') { p += 2; c = 0x10000 + ((c - 0xD800) << 10) + (Hex4() - 0xDC00); }
                Utf8(s, c);
            } else s += e;
        }
        if (p >= end) Fail();
        p++;
        return s;
    }
public:
    explicit JsonReader(const std::string& s) : p(s.data()), end(s.data() + s.size()) {
        if (s.size() >= 3 && s.compare(0, 3, "\xEF\xBB\xBF") == 0) p += 3;
    }
    Json Value() {
        if (++depth > 16) Fail();
        Json v;
        char c = Peek();
        if (c == '{') {
            p++; v.type = Json::Obj;
            while (Peek() != '}') {
                std::string k = String();
                for (auto& ch : k) ch = (char)tolower((unsigned char)ch);
                if (Peek() != ':') Fail();
                p++;
                v.obj[k] = Value();
                if (Peek() == ',') p++; else if (*p != '}') Fail();
            }
            p++;
        } else if (c == '[') {
            p++; v.type = Json::Arr;
            while (Peek() != ']') {
                v.arr.push_back(Value());
                if (v.arr.size() > 64) Fail();
                if (Peek() == ',') p++; else if (*p != ']') Fail();
            }
            p++;
        } else if (c == '"') { v.type = Json::Str; v.str = String(); }
        else if (end - p >= 4 && std::string(p, 4) == "null") { p += 4; }
        else if (end - p >= 4 && std::string(p, 4) == "true") { p += 4; v.type = Json::Bool; v.num = 1; }
        else if (end - p >= 5 && std::string(p, 5) == "false") { p += 5; v.type = Json::Bool; }
        else {
            std::string n;
            while (p < end && std::string("+-.eE0123456789").find(*p) != std::string::npos) n += *p++;
            if (n.empty()) Fail();
            v.type = Json::Num; v.num = atof(n.c_str());
        }
        depth--;
        return v;
    }
    void Finish() { Skip(); if (p != end) Fail(); }
};

inline std::string Quote(const std::string& s) {
    std::string o = "\"";
    for (unsigned char c : s) {
        if (c == '"' || c == '\\') { o += '\\'; o += (char)c; }
        else if (c < 32) { char b[8]; snprintf(b, sizeof b, "\\u%04x", c); o += b; }
        else o += (char)c;
    }
    return o + "\"";
}

// Длина имени в символах, а не байтах.
inline int Utf8Length(const std::string& s) {
    int n = 0;
    for (unsigned char c : s) n += (c & 0xC0) != 0x80;
    return n;
}

inline std::string Lower(const std::string& s) {   // латиница и кириллица
    std::string o = s;
    for (size_t i = 0; i < o.size(); i++) {
        unsigned char c = o[i];
        if (c < 0x80) o[i] = (char)tolower(c);
        else if (c == 0xD0 && i + 1 < o.size()) {
            unsigned char d = o[i + 1];
            if (d >= 0x90 && d <= 0x9F) o[i + 1] = d + 0x20;
            else if (d >= 0xA0 && d <= 0xAF) { o[i] = (char)0xD1; o[i + 1] = d - 0x20; }
            else if (d == 0x81) { o[i] = (char)0xD1; o[i + 1] = (char)0x91; }
            i++;
        }
    }
    return o;
}

// ---------------------------------------------------------------- проверка и сохранение
inline void CheckCurve(const CurveT& c, const std::string& name) {
    if (c.size() < 2 || c.size() > 15) throw std::runtime_error("«" + name + "»: нужно 2–15 точек");
    for (size_t i = 0; i < c.size(); i++) {
        if (c[i].t < 0 || c[i].t > 100 || c[i].d < 0 || c[i].d > 100) throw std::runtime_error("«" + name + "»: точка вне диапазона 0–100");
        if (i && (c[i].t <= c[i - 1].t || c[i].d < c[i - 1].d)) throw std::runtime_error("«" + name + "»: температура должна расти, мощность — не убывать");
    }
}

inline void Validate(Config& cfg) {
    Safety& s = cfg.safety;
    s.minDuty = std::clamp(s.minDuty, 20, 60);
    s.cpuEmergency = std::clamp(s.cpuEmergency, 70, 95);
    s.gpuEmergency = std::clamp(s.gpuEmergency, 65, 87);
    s.rampUp = std::clamp(s.rampUp, 1, 10);
    s.rampDown = std::clamp(s.rampDown, 1, 10);
    if ((int)cfg.profiles.size() > Config::MaxProfiles) throw std::runtime_error("не больше 5 профилей");
    std::vector<std::string> names;
    for (auto& p : cfg.profiles) {
        std::string low = Lower(p.name);
        if (p.name.find_first_not_of(" \t") == std::string::npos || std::count(names.begin(), names.end(), low))
            throw std::runtime_error("имя профиля пустое или повторяется");
        names.push_back(low);
        if (Utf8Length(p.name) > Config::MaxName) throw std::runtime_error("имя длиннее 32 символов");
        if (p.preset.empty()) p.preset = p.name == "Тихий" ? "quiet" : p.name == "Игровой" ? "gaming" : "";
        p.hysteresis = std::clamp(p.hysteresis, 0, 5);
        CheckCurve(p.cpu, p.name);
    }
    if (!cfg.active.empty() && cfg.Find(cfg.active) < 0) cfg.active.clear();
}

inline Config ParseConfig(const std::string& text) {
    JsonReader r(text);
    Json root = r.Value();
    r.Finish();
    if (root.type != Json::Obj) throw std::runtime_error("пустой файл");
    auto Int = [](const Json& o, const char* k, int def) {
        const Json* v = o.Get(k);
        if (!v) return def;
        if (v->type != Json::Num || std::fabs(v->num) > 1000) throw std::runtime_error(std::string(k) + ": нужно число");
        return (int)v->num;
    };
    auto Str = [](const Json& o, const char* k) {
        const Json* v = o.Get(k);
        if (!v) return std::string();
        if (v->type != Json::Str) throw std::runtime_error(std::string(k) + ": нужна строка");
        return v->str;
    };
    auto Points = [&](const Json* a) {
        CurveT c;
        if (!a) return c;
        for (auto& e : a->arr) {
            if (!e.Get("tempC") || !e.Get("dutyPercent")) throw std::runtime_error("в точке нет tempC или dutyPercent");
            c.push_back({Int(e, "tempC", 0), Int(e, "dutyPercent", 0)});
        }
        return c;
    };
    Config cfg;
    cfg.language = Str(root, "language");
    cfg.active = Str(root, "activeProfile");
    if (const Json* s = root.Get("safety")) {
        Safety d;
        cfg.safety = {Int(*s, "minDutyPercent", d.minDuty), Int(*s, "cpuEmergencyC", d.cpuEmergency), Int(*s, "gpuEmergencyC", d.gpuEmergency),
                      Int(*s, "rampUpPercentPerSec", d.rampUp), Int(*s, "rampDownPercentPerSec", d.rampDown)};
    }
    if (const Json* list = root.Get("profiles")) {
        for (auto& e : list->arr) {
            Profile p;
            p.name = Str(e, "name");
            p.preset = Str(e, "preset");
            p.hysteresis = Int(e, "hysteresisC", 2);
            p.cpu = Points(e.Get("cpuCurve"));
            cfg.profiles.push_back(p);
        }
    }
    Validate(cfg);
    return cfg;
}

inline std::string SerializeConfig(const Config& c) {
    auto Str = [](const std::string& s) { return s.empty() ? std::string("null") : Quote(s); };
    auto Points = [](const CurveT& v) {
        std::string o = "[";
        for (size_t i = 0; i < v.size(); i++)
            o += (i ? ", " : "") + std::string("{ \"tempC\": ") + std::to_string(v[i].t) + ", \"dutyPercent\": " + std::to_string(v[i].d) + " }";
        return o + "]";
    };
    const Safety& s = c.safety;
    std::string o = "{\n  \"language\": " + Str(c.language) + ",\n  \"activeProfile\": " + Str(c.active) + ",\n  \"safety\": {\n"
        "    \"minDutyPercent\": " + std::to_string(s.minDuty) + ",\n    \"cpuEmergencyC\": " + std::to_string(s.cpuEmergency) +
        ",\n    \"gpuEmergencyC\": " + std::to_string(s.gpuEmergency) + ",\n    \"rampUpPercentPerSec\": " + std::to_string(s.rampUp) +
        ",\n    \"rampDownPercentPerSec\": " + std::to_string(s.rampDown) + "\n  },\n  \"profiles\": [";
    for (size_t i = 0; i < c.profiles.size(); i++) {
        const Profile& p = c.profiles[i];
        o += (i ? "," : "") + std::string("\n    {\n      \"name\": ") + Quote(p.name) + ",\n";
        if (!p.preset.empty()) o += "      \"preset\": " + Quote(p.preset) + ",\n";
        o += "      \"hysteresisC\": " + std::to_string(p.hysteresis) + ",\n      \"cpuCurve\": " + Points(p.cpu);
        o += "\n    }";
    }
    return o + "\n  ]\n}\n";
}

// ---------------------------------------------------------------- кривая
// Линейная интерполяция; за краями берётся крайняя точка.
inline double Evaluate(const CurveT& c, double t) {
    if (t <= c.front().t) return c.front().d;
    for (size_t i = 1; i < c.size(); i++)
        if (t <= c[i].t) return c[i - 1].d + (c[i].d - c[i - 1].d) * (t - c[i - 1].t) / (c[i].t - c[i - 1].t);
    return c.back().d;
}

// Шкала EC: 0..229. Значения выше 229 на этих прошивках останавливают вентиляторы.
inline int ToRaw(int pct) { return (int)std::lround(std::clamp(pct, 0, 100) * 229 / 100.0); }
inline int ToPercent(int raw) { return (int)std::lround(std::clamp(raw, 0, 229) * 100.0 / 229); }
// Обороты прошивка отдаёт с переставленными байтами (0x9F0E → 0x0E9F).
inline int SwapRpm(int v) { return ((v & 0xFF) << 8) | ((v >> 8) & 0xFF); }

// Правка мышью: кривая всегда остаётся допустимой.
inline void MovePoint(CurveT& c, int i, int t, int d, int minDuty) {
    int lo = i > 0 ? c[i - 1].t + 1 : 0, hi = i < (int)c.size() - 1 ? c[i + 1].t - 1 : 100;
    t = std::clamp(t, lo, std::max(lo, hi));
    d = std::clamp(d, minDuty, 100);
    for (int j = 0; j < (int)c.size(); j++) {
        if (j < i && c[j].d > d) c[j].d = d;
        if (j > i && c[j].d < d) c[j].d = d;
    }
    c[i] = {t, d};
}
inline int AddPoint(CurveT& c, int t, int d, int minDuty) {
    t = std::clamp(t, 0, 100);
    if (c.size() >= 15) return -1;
    int i = 0;
    for (auto& p : c) { if (p.t == t) return -1; if (p.t < t) i++; }
    int lo = i > 0 ? c[i - 1].d : std::min(minDuty, c[0].d), hi = i < (int)c.size() ? c[i].d : 100;
    c.insert(c.begin() + i, {t, std::clamp(d, lo, hi)});
    return i;
}
inline bool RemovePoint(CurveT& c, int i) {
    if (c.size() <= 2 || i < 0 || i >= (int)c.size()) return false;
    c.erase(c.begin() + i);
    return true;
}

// ---------------------------------------------------------------- управление
struct Telemetry { int cpu = 0, gpu = 0, cpuRpm = 0, gpuRpm = 0; };
struct FanState { bool autoMode = false, fixedMode = false, step = false; int cpuRaw = 0, gpuRaw = 0; };

// Ошибки транспорта передаются исключениями.
struct IFanController {
    virtual Telemetry Read() = 0;
    virtual FanState ReadState() = 0;
    virtual FanState ReadControl() { return ReadState(); }   // только для проверки: режим и мощность
    // Взять управление и задать мощность. known — только что прочитанное состояние, чтобы не читать дважды.
    virtual void SetDuty(int percent, const FanState* known = nullptr) = 0;
    virtual void Release() = 0;              // вернуть прошивке
    virtual ~IFanController() = default;
};

// Сухой прогон: настоящие датчики, записи только в журнал.
struct DryRunController : IFanController {
    IFanController& hw; std::function<void(const std::string&)> log; std::optional<FanState> fake;
    DryRunController(IFanController& h, std::function<void(const std::string&)> l) : hw(h), log(l) {}
    Telemetry Read() override { return hw.Read(); }
    FanState ReadState() override { return fake ? *fake : hw.ReadState(); }
    void SetDuty(int p, const FanState* = nullptr) override { fake = FanState{false, true, false, ToRaw(p), ToRaw(p)}; log("[dry-run] вентиляторы " + std::to_string(p) + "%"); }
    void Release() override { fake.reset(); log("[dry-run] возврат управления прошивке"); }
};

struct Status {
    std::optional<Telemetry> telemetry;
    int duty = -1;               // -1 — управляет прошивка
    bool emergency = false;
    std::string fault;
};

class FanEngine {
    static constexpr double VerifyEverySec = 10, CalmTempC = 60, HotTempC = 85, EmergencyHoldSec = 3, GapMeansSleepSec = 15, TakeoverQuietSec = 120;
    static constexpr int MaxBadReads = 3;

    IFanController& hw;
    std::function<void(const std::string&)> log;
    std::optional<Profile> profile;
    Safety safety;
    bool held = false, emergency = false;
    bool resync = false;   // после паузы или сна заново прочитать фактическую мощность
    bool quick = false;    // профиль только что применил пользователь: разгон без задержки
    double lastTakeover = -1e9;
    double duty = 0, now = 0, lastVerify = 0, holdOff = 0, hotFor = 0;
    std::optional<double> cpuTemp, gpuTemp, cpuSmooth, gpuSmooth;
    int written = -1, badReads = 0, writeErrors = 0, mismatch = 0;

public:
    std::string fault;
    FanEngine(IFanController& h, std::function<void(const std::string&)> l) : hw(h), log(l) {}
    bool HoldsControl() const { return held; }

    // nullptr — «Стоковый» режим.
    void Apply(const Profile* p, const Safety& s, bool byUser = false) {
        if (p) profile = *p; else profile.reset();
        safety = s;
        fault.clear();
        badReads = writeErrors = mismatch = 0;
        lastTakeover = -1e9;
        quick = byUser;
        cpuTemp.reset(); gpuTemp.reset(); cpuSmooth.reset(); gpuSmooth.reset();
        hotFor = 0;
        emergency = false;   // пороги и профиль новые: перегрев оценивается заново
        written = -1;
        if (!p) ReleaseIfHeld();
    }

    // Перед сном, паузой и выходом.
    void ReleaseIfHeld() {
        if (!held) return;
        try {
            hw.Release();
            held = false;
            written = -1;
            log("Управление возвращено прошивке");
        } catch (const std::exception& ex) {
            log(std::string("ОШИБКА возврата управления: ") + ex.what() + " — ставлю 100%");
            try { hw.SetDuty(100); } catch (const std::exception& e2) { log(std::string("ОШИБКА: ") + e2.what()); }
        }
    }

    // После пробуждения: подождать и захватить управление заново.
    void Resume(double delaySec = 5) {
        holdOff = delaySec;
        // held не сбрасываем: если захват ещё за нами, отказ или «Стоковый» обязаны его отпустить.
        resync = true;
        emergency = false;
        written = -1;
        cpuTemp.reset(); gpuTemp.reset(); cpuSmooth.reset(); gpuSmooth.reset();
        hotFor = 0;
        badReads = writeErrors = mismatch = 0;
        lastTakeover = -1e9;
        quick = false;
    }

    Status Tick(double dt) {
        now += dt;
        if (dt > GapMeansSleepSec && profile) { log("Долгая пауза (сон?) — применяю профиль заново"); Resume(0); }

        std::optional<Telemetry> t;
        try { t = hw.Read(); } catch (const std::exception& ex) { log(std::string("Ошибка чтения датчиков: ") + ex.what()); }

        if (!profile || !fault.empty()) return MakeStatus(t);
        if (holdOff > 0) { holdOff -= dt; return MakeStatus(t); }

        if (!t || !Valid(t->cpu)) {
            if (++badReads >= MaxBadReads) Fail("нет достоверной температуры CPU");
            return MakeStatus(t);
        }
        badReads = 0;
        int cpu = t->cpu;
        int gpu = Valid(t->gpu) ? t->gpu : cpu;   // видеокарта спит → 0

        // Аварийный порог: 100%, если перегрев держится 3 с или превышен на 5 °C. Снятие на 5 °C ниже.
        bool over = cpu >= safety.cpuEmergency || gpu >= safety.gpuEmergency;
        bool wayOver = cpu >= safety.cpuEmergency + 5 || gpu >= safety.gpuEmergency + 3;
        hotFor = over ? hotFor + std::min(dt, 2.0) : 0;
        if (wayOver || hotFor >= EmergencyHoldSec) {
            if (!emergency) log("АВАРИЙНЫЙ режим: CPU " + std::to_string(cpu) + " GPU " + std::to_string(gpu));
            emergency = true;
        } else if (emergency && cpu < safety.cpuEmergency - 5 && gpu < safety.gpuEmergency - 5) {
            emergency = false;
            log("Аварийный режим снят");
        }

        // Сглаживание: рост учитывается быстрее, чем спад.
        cpuSmooth = Smooth(cpuSmooth, cpu, dt);
        gpuSmooth = Smooth(gpuSmooth, gpu, dt);
        int h = profile->hysteresis;
        if (!cpuTemp || std::fabs(*cpuSmooth - *cpuTemp) > h) cpuTemp = cpuSmooth;
        if (!gpuTemp || std::fabs(*gpuSmooth - *gpuTemp) > h) gpuTemp = gpuSmooth;

        // На AM6H оба вентилятора слушаются одного значения: кривая считается от самого горячего датчика.
        double target = Evaluate(profile->cpu, std::max(*cpuTemp, *gpuTemp));
        target = std::clamp(target, (double)safety.minDuty, 100.0);

        try {
            std::optional<FanState> fresh;
            if (!held || resync) {   // стартуем с фактической мощности, чтобы не было скачка
                fresh = hw.ReadState();
                duty = std::max(ToPercent(fresh->cpuRaw), safety.minDuty);
                resync = false;
            }
            // После действия пользователя идём к цели на полной скорости, потом снова плавно.
            duty = Ramp(duty, target, quick ? HotTempC : std::max(*cpuSmooth, *gpuSmooth), std::min(dt, 2.5));
            if (duty == target) quick = false;
            if (emergency) duty = 100;

            int want = (int)std::lround(duty);
            if (held && now - lastVerify >= VerifyEverySec) Verify();
            if (!fault.empty()) return MakeStatus(t);

            // Мелкие шаги не отправляем: меньше записей и нет «дрожания» оборотов.
            if (written < 0 || std::abs(want - written) >= 2 || (want != written && want == (int)std::lround(emergency ? 100 : target))) {
                bool first = !held;
                held = true;               // до записи: частичный захват тоже надо отпускать
                hw.SetDuty(want, fresh ? &*fresh : nullptr);
                written = want;
                if (first) { lastVerify = now; log("Управление взято: " + std::to_string(want) + "%"); }
            }
            writeErrors = 0;
        } catch (const std::exception& ex) {
            log(std::string("Ошибка записи: ") + ex.what());
            written = -1;
            if (++writeErrors >= MaxBadReads) Fail("запись в WMI не проходит");
        }
        return MakeStatus(t);
    }

private:
    void Verify() {   // режим и мощность должны совпадать с заданными
        lastVerify = now;
        if (written < 0) return;
        FanState s = hw.ReadControl();
        if (!s.fixedMode || s.autoMode) {
            // Другие программы (например, утилиты производителя) не заставляют уступать:
            // пока выбран профиль, применяем его снова. «Стоковый» или пауза отдают управление.
            if (now - lastTakeover > TakeoverQuietSec) log("Режим вентиляторов изменён извне — применяю заново");
            lastTakeover = now;
            written = -1;
            return;
        }
        bool off = std::abs(s.cpuRaw - ToRaw(written)) > 12 || std::abs(s.gpuRaw - ToRaw(written)) > 12;
        mismatch = off ? mismatch + 1 : 0;
        if (off) { log("Расхождение: прочитанная мощность не совпадает с заданной"); written = -1; }
        if (mismatch >= 3) Fail("вентиляторы не выполняют заданную мощность");
    }

    void Fail(const std::string& reason) {
        fault = reason;
        log("ОТКАЗ: " + reason + ". Возврат к стоковому управлению");
        ReleaseIfHeld();
    }

    static double Smooth(const std::optional<double>& old, int value, double dt) {
        if (!old) return value;
        return *old + (value - *old) * (1 - std::exp(-dt / (value > *old ? 3.0 : 8.0)));
    }

    // %/с: 1 при 60 °C и ниже, максимум из настроек при 85 °C и выше.
    double Ramp(double cur, double target, double temp, double dt) const {
        double k = std::clamp((temp - CalmTempC) / (HotTempC - CalmTempC), 0.0, 1.0);
        double up = 1 + (safety.rampUp - 1) * k, down = 1 + (safety.rampDown - 1) * k;
        return cur + std::clamp(target - cur, -down * dt, up * dt);
    }

    static bool Valid(int c) { return c > 0 && c <= 115; }

    Status MakeStatus(const std::optional<Telemetry>& t) const {
        return {t, held ? written : -1, emergency && held, fault};
    }
};

}  // namespace afc
