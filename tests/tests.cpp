// Тесты логики без железа. Сборка: g++ -std=c++17 tests/tests.cpp -o tests && ./tests profiles.json
#include <fstream>
#include <iostream>
#include <sstream>
#include "../src/core.h"
using namespace afc;

static int failed = 0;
static void Check(bool ok, const std::string& name) { std::cout << (ok ? "OK   " : "FAIL ") << name << "\n"; failed += !ok; }

struct Fake : IFanController {
    int cpu = 50, gpu = 40, writes = 0, releases = 0, pct = 0;
    bool ignore = false;
    FanState state{true, false, false, 116, 116};
    Telemetry Read() override { if (broken) throw std::runtime_error("датчик"); return {cpu, gpu, 3000, 3000}; }
    FanState ReadState() override { stateReads++; return state; }
    void ForceAuto() { state.autoMode = true; state.fixedMode = false; }
    bool broken = false; int stateReads = 0;
    void SetDuty(int p, const FanState* = nullptr) override { writes++; pct = p; state = {false, true, false, ignore ? 0 : ToRaw(p), ignore ? 0 : ToRaw(p)}; }
    void Release() override { releases++; ForceAuto(); }
};

static bool Rejects(const std::string& json) {
    try { ParseConfig(json); return false; } catch (const std::exception&) { return true; }
}

int main(int argc, char** argv) {
    std::ifstream f(argc > 1 ? argv[1] : "profiles.json", std::ios::binary);
    std::stringstream ss; ss << f.rdbuf();
    Config cfg = ParseConfig(ss.str());
    Safety safety = cfg.safety;
    Profile flat{"f", "", {{0, 50}, {100, 50}}};
    auto quiet = [](const std::string&) {};

    Check(cfg.active.empty() && cfg.profiles.size() == 2, "пример: стоковый по умолчанию, два профиля");
    Check(Evaluate({{40, 20}, {60, 60}}, 50) == 40, "интерполяция");
    Check(ToRaw(100) == 229 && ToRaw(500) == 229 && ToRaw(25) == 57, "шкала 0..229");
    Check(SwapRpm(40718) == 3743, "перестановка байтов RPM");
    Check(Rejects(R"({"profiles":[{"name":"x","cpuCurve":[{"tempC":50,"dutyPercent":60},{"tempC":40,"dutyPercent":30}]}]})"), "неверная кривая отклонена");
    Check(Rejects("{") && Rejects("[1]") && Rejects(R"({"profiles":[{"name":"x"}]})") && Rejects(R"({} x)"), "битый файл отклоняется");
    Check(ParseConfig(R"({"activeProfile":"нет такого","safety":{"minDutyPercent":0}})").safety.minDuty == 20, "пределы безопасности зажимаются");
    Check(ParseConfig("\xEF\xBB\xBF{ /* к */ \"Language\": \"\\u0065n\", \"profiles\": [], }").language == "en", "BOM, комментарии, \\u");

    {   Fake hw; FanEngine e(hw, quiet); e.Apply(nullptr, safety);
        for (int i = 0; i < 20; i++) e.Tick(1);
        Check(!hw.writes && !hw.releases, "стоковый: ни одной записи"); }
    {   Fake hw; FanEngine e(hw, quiet); Profile p{"h", "", {{40, 25}, {80, 100}}}; e.Apply(&p, safety);
        hw.cpu = 80; int prev = 51; bool smooth = true;
        for (int i = 0; i < 30; i++) { e.Tick(1); smooth &= std::abs(hw.pct - prev) <= 10; prev = hw.pct; }
        Check(smooth && hw.pct == 100, "плавный разгон ≤10%/с");
        hw.cpu = 60; for (int i = 0; i < 40; i++) e.Tick(1);
        int held = hw.pct, writes = hw.writes;
        hw.cpu = 62; e.Tick(1); hw.cpu = 58; e.Tick(1);
        Check(hw.pct == held && hw.writes == writes, "гистерезис ±2°C");
        hw.cpu = 90; e.Tick(1); Check(hw.pct < 100, "короткий всплеск не включает 100%");
        e.Tick(1); e.Tick(1); Check(hw.pct == 100, "перегрев 3 с → 100%");
        e.Apply(nullptr, safety); Check(hw.releases == 1 && !hw.state.fixedMode, "переход в стоковый возвращает управление"); }
    {   Fake hw; FanEngine e(hw, quiet); e.Apply(&flat, safety); e.Tick(1); hw.cpu = 0;
        for (int i = 0; i < 3; i++) e.Tick(1);
        Check(!e.fault.empty() && hw.releases == 1, "отказ датчика → возврат прошивке"); }
    {   Fake hw; FanEngine e(hw, quiet); e.Apply(&flat, safety); e.Tick(1); hw.ForceAuto();
        for (int i = 0; i < 12; i++) e.Tick(1);
        Check(hw.state.fixedMode && e.fault.empty(), "перехват режима → повторное применение");
        for (int i = 0; i < 60; i++) { hw.ForceAuto(); e.Tick(5); }
        e.Tick(5); e.Tick(5);
        Check(e.fault.empty() && hw.state.fixedMode && !hw.releases, "постоянный перехват → профиль удерживается"); }
    {   Fake hw; FanEngine e(hw, quiet); Profile p{"q", "", {{0, 100}, {100, 100}}};
        e.Apply(&p, safety, true); for (int i = 0; i < 6; i++) e.Tick(1);
        Check(hw.pct == 100, "«Применить» → цель за секунды, а не минуту");
        Fake slow; FanEngine e2(slow, quiet); e2.Apply(&p, safety); for (int i = 0; i < 6; i++) e2.Tick(1);
        Check(slow.pct < 70, "без действия пользователя разгон плавный"); }
    {   Fake hw; FanEngine e(hw, quiet); e.Apply(&flat, safety); hw.ignore = true;
        for (int i = 0; i < 40; i++) e.Tick(1);
        Check(!e.fault.empty(), "железо не выполняет команду → отказ"); }
    {   Fake hw; FanEngine e(hw, quiet); e.Apply(&flat, safety); e.Tick(1); hw.ForceAuto(); int w = hw.writes; e.Tick(60);
        Check(hw.writes == w + 1 && hw.state.fixedMode, "разрыв по времени (сон) → повторный захват"); }
    for (bool gpuHot : {false, true}) {   // обороты задаёт самый горячий из двух датчиков
        Fake hw; FanEngine e(hw, quiet); Profile p{"2", "", {{40, 30}, {80, 70}}};
        hw.cpu = gpuHot ? 50 : 70; hw.gpu = gpuHot ? 70 : 50;
        e.Apply(&p, safety); for (int i = 0; i < 40; i++) e.Tick(1);
        Check(hw.pct == 60, gpuHot ? "горячее GPU → кривая от GPU" : "горячее CPU → кривая от CPU"); }
    {   Config old = ParseConfig(R"({"profiles":[{"name":"x","cpuCurve":[{"tempC":40,"dutyPercent":30},{"tempC":80,"dutyPercent":70}],"gpuCurve":[{"tempC":40,"dutyPercent":90},{"tempC":80,"dutyPercent":100}]}]})");
        Check(old.profiles[0].cpu == CurveT{{40, 30}, {80, 70}} && SerializeConfig(old).find("gpuCurve") == std::string::npos, "старая кривая GPU отбрасывается, кривая CPU сохраняется"); }
    {   CurveT c{{40, 30}, {60, 50}, {80, 90}};
        MovePoint(c, 0, 70, 70, 25);
        Check(c[0] == Point{59, 70} && c[1].d == 70 && c[2].d == 90, "перетаскивание сохраняет порядок");
        Check(AddPoint(c, 70, 10, 25) == 2 && c[2].d == 70, "добавление точки не убывает");
        Check(AddPoint(c, 70, 50, 25) == -1, "дубль температуры запрещён");
        while (RemovePoint(c, 0)) {}
        Check(c.size() == 2, "минимум две точки");
        Config a; a.language = "en"; a.profiles = {{"Ночной \"Ёж\"", "", c}}; a.active = a.profiles[0].name;
        Config b = ParseConfig(SerializeConfig(a));
        Check(b.profiles[0].name == a.profiles[0].name && b.active == a.active && b.language == "en" && b.profiles[0].cpu == c, "русское имя, язык и кривые сохраняются"); }
    {   auto After = [&](int temp) {
            Fake hw; FanEngine e(hw, quiet); Profile p{"r", "", {{40, 30}, {50, 100}}}; e.Apply(&p, safety);
            hw.cpu = temp; for (int i = 0; i < 6; i++) e.Tick(1);
            return hw.pct; };
        int a = After(55), b = After(72), c = After(86);
        Check(a < b && b < c, "чем горячее, тем быстрее разгон");
        Fake hw; FanEngine e(hw, quiet); e.Apply(&flat, safety); e.Tick(1); hw.cpu = 96; e.Tick(1);
        Check(hw.pct == 100, "сильный перегрев → 100% сразу");
        Check(ParseConfig(R"({"profiles":[{"name":"Тихий","cpuCurve":[{"tempC":40,"dutyPercent":30},{"tempC":60,"dutyPercent":60}]}]})").profiles[0].preset == "quiet", "старый профиль получает перевод названия");
        Check(Rejects(R"({"profiles":[{"name":"Ёж","cpuCurve":[{"tempC":1,"dutyPercent":1},{"tempC":2,"dutyPercent":2}]},{"name":"ёж","cpuCurve":[{"tempC":1,"dutyPercent":1},{"tempC":2,"dutyPercent":2}]}]})"), "дубль имени без учёта регистра"); }

    for (bool resume : {false, true}) {   // после смены профиля и пробуждения аварийный режим не «залипает»
        Fake hw; FanEngine e(hw, quiet); e.Apply(&flat, safety); e.Tick(1); hw.cpu = 96; e.Tick(1);
        hw.cpu = 87; if (resume) e.Resume(0); else e.Apply(&flat, safety);
        Status s = e.Tick(1);
        Check(!s.emergency && hw.pct < 100, resume ? "пробуждение сбрасывает аварийный режим" : "смена профиля сбрасывает аварийный режим"); }
    {   Fake hw; FanEngine e(hw, quiet); e.Apply(&flat, safety); e.Tick(1); hw.broken = true;
        e.Tick(20); for (int i = 0; i < 5; i++) e.Tick(1);
        Check(!e.fault.empty() && hw.releases == 1 && !hw.state.fixedMode, "пауза + отказ датчика → управление возвращено"); }
    {   Fake hw; FanEngine e(hw, quiet); e.Apply(&flat, safety); e.Tick(1); e.Resume(5); e.Apply(nullptr, safety);
        Check(hw.releases == 1, "«Стоковый» сразу после пробуждения отпускает захват"); }
    {   bool round = true; for (int v = 0; v <= 100; v++) round &= ToPercent(ToRaw(v)) == v;
        Check(round, "ToPercent(ToRaw(p)) == p для 0..100");
        bool swap = true; for (int v = 0; v <= 0xFFFF; v++) swap &= SwapRpm(SwapRpm(v)) == v;
        Check(swap, "SwapRpm обратима");
        auto Curve = [](int n) { std::string s; for (int i = 0; i < n; i++) s += (i ? "," : "") + std::string("{\"tempC\":") + std::to_string(i + 1) + ",\"dutyPercent\":50}"; return "[" + s + "]"; };
        auto Prof = [&](const std::string& name, const std::string& curve) { return "{\"name\":\"" + name + "\",\"cpuCurve\":" + curve + "}"; };
        auto One = [&](const std::string& p) { return "{\"profiles\":[" + p + "]}"; };
        std::string six, ru32; for (int i = 0; i < 6; i++) six += (i ? "," : "") + Prof(std::to_string(i), Curve(2));
        for (int i = 0; i < 32; i++) ru32 += "ё";
        Check(!Rejects(One(Prof(ru32, Curve(15)))), "32 русские буквы и 15 точек допустимы");
        Check(Rejects(One(Prof(ru32 + "ё", Curve(2)))) && Rejects(One(Prof(" ", Curve(2)))), "длинное и пустое имя отклоняются");
        Check(Rejects(One(six)) && Rejects(One(Prof("x", Curve(1)))) && Rejects(One(Prof("x", Curve(16)))), "лимиты профилей и точек");
        Check(Rejects(One(Prof("x", R"([{"tempC":50,"dutyPercent":50},{"tempC":50,"dutyPercent":60}])"))) &&
              Rejects(One(Prof("x", R"([{"tempC":50,"dutyPercent":50},{"tempC":101,"dutyPercent":60}])"))), "равные температуры и выход за 0–100"); }
    {   Fake hw; FanEngine e(hw, quiet); e.Apply(&flat, safety); e.Tick(1); int reads = hw.stateReads; e.Tick(1);
        Check(reads == 1 && hw.stateReads == 1, "захват читает состояние один раз"); }

    std::cout << (failed ? "ПРОВАЛЕНО: " + std::to_string(failed) : std::string("ВСЕ ТЕСТЫ ПРОЙДЕНЫ")) << "\n";
    return failed;
}
