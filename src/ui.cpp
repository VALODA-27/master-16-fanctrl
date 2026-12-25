// Окно программы: рисуется средствами GDI+, которые уже есть в Windows.
// Создаётся по требованию и при закрытии полностью уничтожается вместе с буферами.
#include <windows.h>
#include <windowsx.h>
#include <dwmapi.h>
#include <algorithm>
namespace Gdiplus { using std::min; using std::max; }
#include <gdiplus.h>
#include "app.h"

namespace afc {
using namespace Gdiplus;

namespace {

enum Id { None = 0, LangRu = 1, LangEn = 2, Stock = 10, FirstProfile = 11, New = 20, Copy = 21, Delete = 22,
          Save = 33, Undo = 34, AutoStart = 40, Exit = 41, Tray = 42, Help = 43 };

constexpr int Width = 760, Height = 612;
const RectF Graph(70, 318, 656, 210);    // поле графика в логических точках
constexpr int MinT = 30, MaxT = 100, WarnT = 85;

struct Palette {
    Color back, card, line, text, dim, accent, onAccent, red, grid;
};
Palette Theme(bool dark) {
    if (dark)
        return {Color(32, 32, 32), Color(43, 43, 43), Color(62, 62, 62), Color(242, 242, 242), Color(155, 155, 155),
                Color(96, 205, 255), Color(0, 30, 45), Color(255, 99, 97), Color(16, 255, 255, 255)};
    return {Color(243, 243, 243), Color(255, 255, 255), Color(226, 226, 226), Color(27, 27, 27), Color(112, 112, 112),
            Color(0, 95, 184), Color(255, 255, 255), Color(196, 43, 28), Color(14, 0, 0, 0)};
}

// Акцентный цвет Windows: в тёмной теме берётся светлый оттенок, в светлой — тёмный.
void UseSystemAccent(Palette& p, bool dark) {
    BYTE colors[32];
    DWORD n = sizeof colors;
    if (RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\Accent", L"AccentPalette",
                     RRF_RT_REG_BINARY, nullptr, colors, &n) != ERROR_SUCCESS || n < 32) return;
    const BYTE* c = colors + (dark ? 1 : 4) * 4;
    p.accent = Color(c[0], c[1], c[2]);
}

struct Hot { int id; RectF r; bool enabled; };

struct Window {
    App* app = nullptr;
    HWND hwnd = nullptr, edit = nullptr;
    HFONT editFont = nullptr;
    HBRUSH editBrush = nullptr;
    float scale = 1;
    bool dark = false, offscreen = false;
    Palette c = Theme(false);
    std::vector<Hot> hot;
    int hover = None, pressed = None;

    // редактор
    std::string editName;            // какой профиль открыт
    Profile draft;
    bool editing = false, dirty = false, loading = false;
    bool autoStart = false, modal = false;
    int selected = -1, hoverPoint = -1;
    bool drag = false;
};
Window* w = nullptr;
ULONG_PTR gdiToken = 0;

// ------------------------------------------------------------ рисование
struct Painter {
    Graphics& g;
    const Palette& c;
    Painter(Graphics& graphics, const Palette& palette) : g(graphics), c(palette) {
        g.SetSmoothingMode(SmoothingModeAntiAlias);
        g.SetTextRenderingHint(TextRenderingHintAntiAliasGridFit);
        g.SetPixelOffsetMode(PixelOffsetModeHalf);
    }
    static void Round(GraphicsPath& p, RectF r, float radius) {
        float d = radius * 2;
        p.AddArc(r.X, r.Y, d, d, 180, 90);
        p.AddArc(r.GetRight() - d, r.Y, d, d, 270, 90);
        p.AddArc(r.GetRight() - d, r.GetBottom() - d, d, d, 0, 90);
        p.AddArc(r.X, r.GetBottom() - d, d, d, 90, 90);
        p.CloseFigure();
    }
    void Box(RectF r, float radius, Color fill, Color border) {
        GraphicsPath p;
        Round(p, r, radius);
        SolidBrush b(fill);
        g.FillPath(&b, &p);
        if (border.GetAlpha()) { Pen pen(border, 1); g.DrawPath(&pen, &p); }
    }
    void Text(const std::wstring& s, RectF r, float size, Color color, StringAlignment align = StringAlignmentNear,
              bool bold = false, const wchar_t* face = L"Segoe UI") {
        FontFamily family(bold ? L"Segoe UI Semibold" : face);
        Font font(&family, size, FontStyleRegular, UnitPixel);
        StringFormat f(StringFormat::GenericTypographic());
        f.SetAlignment(align);
        f.SetLineAlignment(StringAlignmentCenter);
        f.SetFormatFlags(f.GetFormatFlags() | StringFormatFlagsNoWrap | StringFormatFlagsMeasureTrailingSpaces);
        f.SetTrimming(StringTrimmingEllipsisCharacter);
        SolidBrush b(color);
        g.DrawString(s.c_str(), -1, &font, r, &f, &b);
    }
    float Measure(const std::wstring& s, float size, bool bold = false) {
        FontFamily family(bold ? L"Segoe UI Semibold" : L"Segoe UI");
        Font font(&family, size, FontStyleRegular, UnitPixel);
        RectF out;
        g.MeasureString(s.c_str(), -1, &font, PointF(0, 0), StringFormat::GenericTypographic(), &out);
        return out.Width;
    }
};

Color Mix(Color a, Color b, float k) {
    auto M = [k](int x, int y) { return (BYTE)(x + (y - x) * k); };
    return Color(M(a.GetR(), b.GetR()), M(a.GetG(), b.GetG()), M(a.GetB(), b.GetB()));
}

void Button(Painter& p, int id, RectF r, const std::wstring& label, bool accent, bool enabled = true,
            const wchar_t* face = L"Segoe UI", float size = 13) {
    w->hot.push_back({id, r, enabled});
    Color fill = accent ? w->c.accent : w->c.card;
    if (enabled && w->hover == id) fill = Mix(fill, w->c.text, w->pressed == id ? 0.14f : 0.07f);
    p.Box(r, 6, fill, accent ? Color(0, 0, 0, 0) : w->c.line);
    Color ink = accent ? w->c.onAccent : enabled ? w->c.text : Mix(w->c.dim, w->c.card, 0.45f);
    p.Text(label, RectF(r.X + 6, r.Y, r.Width - 12, r.Height), size, ink, StringAlignmentCenter, false, face);
}

void Toggle(Painter& p, int id, float x, float y, const std::wstring& label, bool on) {
    float textW = p.Measure(label, 13) + 4;
    w->hot.push_back({id, RectF(x, y, 48 + textW, 28), true});
    RectF track(x, y + 5, 38, 19);
    p.Box(track, 9.5f, on ? w->c.accent : w->c.card, on ? w->c.accent : w->c.dim);
    SolidBrush knob(on ? w->c.onAccent : w->c.dim);
    float grow = w->hover == id ? 1.0f : 0.0f;
    p.g.FillEllipse(&knob, (on ? x + 22 : x + 4) - grow / 2, y + 8.5f - grow / 2, 12 + grow, 12 + grow);
    p.Text(label, RectF(x + 46, y, textW + 6, 28), 13, w->c.text);
}

Color TempColor(int t) {
    return t >= WarnT ? w->c.red : t >= 72 ? Color(245, 158, 11) : w->c.accent;
}

void DeviceCard(Painter& p, float x, const wchar_t* name, int temp, int rpm) {
    RectF card(x, 70, 354, 122);
    p.Box(card, 8, w->c.card, w->c.line);
    RectF ring(x + 22, card.Y + 17, 90, 90);
    Pen track(w->c.line, 7), value(TempColor(temp), 7);
    for (Pen* pen : {&track, &value}) { pen->SetStartCap(LineCapRound); pen->SetEndCap(LineCapRound); }
    p.g.DrawArc(&track, ring, 135, 270);
    if (temp > 0) p.g.DrawArc(&value, ring, 135, 270 * std::min(temp, 100) / 100.0f);
    p.Text(temp > 0 ? std::to_wstring(temp) + L"°" : L"—", ring, 28, w->c.text, StringAlignmentCenter, true);
    float tx = x + 140;
    p.Text(name, RectF(tx, card.Y + 22, 160, 24), 17, w->c.dim, StringAlignmentNear, true);
    std::wstring speed = rpm > 0 ? std::to_wstring(rpm) : L"0";
    p.Text(speed, RectF(tx, card.Y + 50, 180, 46), 36, w->c.text, StringAlignmentNear, true);
    p.Text(w->app->T(L"об/мин", L"RPM"), RectF(tx + p.Measure(speed, 36, true) + 8, card.Y + 64, 70, 24), 13, w->c.dim);
}

PointF Map(float t, float d) {
    return PointF(Graph.X + Graph.Width * (std::clamp(t, (float)MinT, (float)MaxT) - MinT) / (MaxT - MinT),
                  Graph.Y + Graph.Height * (1 - d / 100));
}
CurveT& Shown() { return w->draft.cpu; }

void DrawGraph(Painter& p) {
    const Palette& c = w->c;
    Pen grid(c.grid, 1);
    for (int d = 0; d <= 100; d += 25) p.g.DrawLine(&grid, Map(MinT, (float)d), Map(MaxT, (float)d));
    for (int t = MinT; t <= MaxT; t += 10) p.g.DrawLine(&grid, Map((float)t, 0), Map((float)t, 100));
    for (int d : {0, 50, 100})
        p.Text(std::to_wstring(d) + L"%", RectF(Graph.X - 44, Map(MinT, (float)d).Y - 8, 34, 16), 11, c.dim, StringAlignmentFar);
    for (int t : {40, 60, 80, 100})
        p.Text(std::to_wstring(t) + L"°", RectF(Map((float)t, 0).X - 20, Graph.GetBottom() + 6, 40, 16), 11, c.dim, StringAlignmentCenter);

    // Предупреждающая отметка 85 °C.
    Color warn(150, c.red.GetR(), c.red.GetG(), c.red.GetB());
    Pen dash(warn, 1.3f);
    REAL pattern[] = {4, 4};
    dash.SetDashPattern(pattern, 2);
    p.g.DrawLine(&dash, Map(WarnT, 0), Map(WarnT, 100));
    p.Text(std::to_wstring(WarnT) + L" °C", RectF(Map(WarnT, 0).X + 5, Graph.GetBottom() - 19, 50, 16), 11, c.red);

    const CurveT& curve = Shown();
    std::vector<PointF> line{Map(MinT, (float)curve.front().d)};
    for (auto& pt : curve) line.push_back(Map((float)pt.t, (float)pt.d));
    line.push_back(Map(MaxT, (float)curve.back().d));
    Pen pen(c.accent, 2.2f);
    pen.SetLineJoin(LineJoinRound);
    p.g.DrawLines(&pen, line.data(), (int)line.size());

    // Где сейчас находятся CPU и GPU на кривой. Закрашенная точка — самый горячий: он задаёт обороты.
    if (w->app->status.telemetry) {
        const Telemetry& t = *w->app->status.telemetry;
        auto Mark = [&](int temp, const wchar_t* name, bool hot) {
            if (temp <= 0) return;   // видеокарта спит
            PointF at = Map((float)temp, (float)std::max(Evaluate(curve, temp), (double)w->app->config.safety.minDuty));
            float r = hot ? 5.0f : 3.5f;
            SolidBrush fill(hot ? TempColor(temp) : c.dim);   // серая: не путать с точками кривой
                        p.g.FillEllipse(&fill, at.X - r, at.Y - r, r * 2, r * 2);
            // Горячий подписан слева сверху, второй — справа снизу: подписи не налезают друг на друга и на линию.
            float width = p.Measure(name, 11) + 6;
            p.Text(name, RectF(hot ? at.X - width - 2 : at.X + 2, hot ? at.Y - 21 : at.Y + 5, width, 16), 11,
                   hot ? c.text : c.dim, StringAlignmentCenter);
        };
        if (t.gpu == t.cpu) Mark(t.cpu, L"CPU · GPU", true);
        else {
            Mark(std::min(t.cpu, t.gpu), t.cpu < t.gpu ? L"CPU" : L"GPU", false);
            Mark(std::max(t.cpu, t.gpu), t.cpu < t.gpu ? L"GPU" : L"CPU", true);
        }
    }
    for (int i = 0; i < (int)curve.size(); i++) {
        PointF at = Map((float)curve[i].t, (float)curve[i].d);
        float r = i == w->hoverPoint || (w->drag && i == w->selected) ? 6.5f : 4.5f;
        SolidBrush fill(i == w->selected ? c.accent : c.card);
        Pen rim(c.accent, 2);
        p.g.FillEllipse(&fill, at.X - r, at.Y - r, r * 2, r * 2);
        p.g.DrawEllipse(&rim, at.X - r, at.Y - r, r * 2, r * 2);
    }
    // Подсказка только при наведении или перетаскивании.
    int tip = w->drag ? w->selected : w->hoverPoint;
    if (tip >= 0 && tip < (int)curve.size()) {
        std::wstring s = std::to_wstring(curve[tip].t) + L" °C  ·  " + std::to_wstring(curve[tip].d) + L"%";
        float width = p.Measure(s, 12) + 20;
        PointF at = Map((float)curve[tip].t, (float)curve[tip].d);
        float x = std::clamp(at.X - width / 2, 30.0f, Width - 30 - width);
        float y = at.Y - 36 < Graph.Y - 14 ? at.Y + 12 : at.Y - 36;
        p.Box(RectF(x, y, width, 24), 6, c.back, c.line);
        p.Text(s, RectF(x, y, width, 24), 12, c.text, StringAlignmentCenter);
    }
}

void Paint(Graphics& g) {
    App& a = *w->app;
    const Palette& c = w->c;
    Painter p(g, c);
    g.Clear(c.back);
    w->hot.clear();

    p.Text(a.title, RectF(20, 14, 500, 34), 22, c.text, StringAlignmentNear, true);
    Button(p, LangRu, RectF(Width - 112, 18, 46, 28), L"RU", !a.en);
    Button(p, LangEn, RectF(Width - 66, 18, 46, 28), L"EN", a.en);

    // Строка под названием появляется только при настоящей проблеме или паузе.
    std::wstring notice;
    if (!a.status.fault.empty()) notice = a.T(L"Управление возвращено прошивке: ", L"Control returned to firmware: ") + a.Fault(a.status.fault);
    else if (a.status.emergency) notice = a.T(L"Перегрев: вентиляторы на максимуме", L"Overheating: fans at maximum");
    else if (a.paused) notice = a.T(L"Пауза", L"Paused");
    if (!notice.empty()) p.Text(notice, RectF(20, 48, Width - 40, 18), 12, a.paused && a.status.fault.empty() ? c.dim : c.red);

    Telemetry t = a.status.telemetry.value_or(Telemetry{});
    DeviceCard(p, 20, L"CPU", t.cpu, t.cpuRpm);
    DeviceCard(p, 386, L"GPU", t.gpu, t.gpuRpm);

    // Переключатель режимов.
    float x = 20;
    auto Chip = [&](int id, const std::wstring& label, bool on) {
        float width = std::clamp(p.Measure(label, 13) + 30, 74.0f, 102.0f);
        Button(p, id, RectF(x, 206, width, 32), label, on);
        x += width + 6;
    };
    Chip(Stock, a.T(L"Стоковый", L"Stock"), !a.Active());
    for (int i = 0; i < (int)a.config.profiles.size(); i++)
        Chip(FirstProfile + i, a.Name(a.config.profiles[i]), a.config.active == a.config.profiles[i].name);
    bool room = (int)a.config.profiles.size() < Config::MaxProfiles;
    const wchar_t* icons = L"Segoe MDL2 Assets";
    Button(p, New, RectF(Width - 128, 206, 32, 32), L"\uE710", false, room, icons, 14);
    Button(p, Copy, RectF(Width - 90, 206, 32, 32), L"\uE8C8", false, room && w->editing, icons, 14);
    Button(p, Delete, RectF(Width - 52, 206, 32, 32), L"\uE74D", false, w->editing, icons, 14);

    RectF card(20, 250, Width - 40, 306);
    p.Box(card, 8, c.card, c.line);
    if (w->editing) {
        p.Box(RectF(34, 262, 190, 32), 6, c.card, c.line);
        if (w->offscreen) {
            const Profile* source = a.Active();
            p.Text(source ? a.Name(*source) : L"", RectF(44, 262, 170, 32), 14, c.text);
        }
        if (w->dirty) {
            Button(p, Undo, RectF(Width - 220, 263, 90, 30), a.T(L"Отменить", L"Undo"), false);
            Button(p, Save, RectF(Width - 124, 263, 90, 30), a.T(L"Применить", L"Apply"), true);
        }
        DrawGraph(p);
    } else {
        p.Text(a.T(L"Вентиляторами управляет прошивка", L"The firmware controls the fans"),
               card, 14, c.dim, StringAlignmentCenter);
    }

    Toggle(p, AutoStart, 20, 570, a.T(L"Запускать вместе с Windows", L"Start with Windows"), w->autoStart);
    Button(p, Help, RectF(Width - 358, 568, 82, 32), a.T(L"Справка", L"Help"), false);
    Button(p, Exit, RectF(Width - 268, 568, 82, 32), a.T(L"Выход", L"Exit"), false);
    Button(p, Tray, RectF(Width - 178, 568, 158, 32), a.T(L"Свернуть в трей", L"Minimize to tray"), false);

    // Названия кнопок-значков.
    const wchar_t* hint = w->hover == New ? a.T(L"Новый профиль", L"New profile")
        : w->hover == Copy ? a.T(L"Копия", L"Duplicate") : w->hover == Delete ? a.T(L"Удалить", L"Delete") : nullptr;
    if (hint) {
        float width = p.Measure(hint, 12) + 18;
        float left = std::min((float)Width - 20 - width, (float)(Width - 112 + (w->hover - New) * 38) - width / 2);
        p.Box(RectF(left, 176, width, 24), 6, c.back, c.line);
        p.Text(hint, RectF(left, 176, width, 24), 12, c.text, StringAlignmentCenter);
    }
}

// ------------------------------------------------------------ редактор
void Redraw() { if (w && w->hwnd) InvalidateRect(w->hwnd, nullptr, FALSE); }

void ShowName() {
    if (!w->edit) return;
    int i = w->app->config.Find(w->editName);
    w->loading = true;
    SetWindowTextW(w->edit, i < 0 ? L"" : w->app->Name(w->app->config.profiles[i]).c_str());
    w->loading = false;
    ShowWindow(w->edit, w->editing ? SW_SHOW : SW_HIDE);
    InvalidateRect(w->edit, nullptr, TRUE);
}

void Edit(const std::string& name) {
    int i = w->app->config.Find(name);
    w->editing = i >= 0;
    w->editName = w->editing ? name : "";
    w->draft = w->editing ? w->app->config.profiles[i] : Profile{};
    w->dirty = w->drag = false;
    w->selected = w->hoverPoint = -1;
    ShowName();
    Redraw();
}

int Ask(const wchar_t* text, UINT flags) {
    w->modal = true;
    int r = MessageBoxW(w->hwnd, text, L"Master 16 fanctrl", flags);
    if (w) w->modal = false;
    return r;
}

bool Push(const Config& next, bool reapply) {
    try { Commit(*w->app, next, reapply); return true; }
    catch (const std::exception& ex) { Ask(Wide(ex.what()).c_str(), MB_ICONWARNING); return false; }
}

bool NameIsFree(const std::wstring& name, const std::string& except) {
    if (name.empty()) return false;
    for (auto& p : w->app->config.profiles) {
        if (p.name == except) continue;
        for (const std::wstring& other : {Wide(p.name), w->app->Name(p)})
            if (CompareStringOrdinal(name.c_str(), -1, other.c_str(), -1, TRUE) == CSTR_EQUAL) return false;
    }
    return true;
}

bool SaveDraft() {
    if (!w->editing || !w->dirty) return true;
    App& a = *w->app;
    int i = a.config.Find(w->editName);
    if (i < 0) return true;
    wchar_t buf[128];
    GetWindowTextW(w->edit, buf, 128);
    std::wstring typed = buf;
    typed.erase(0, typed.find_first_not_of(L' '));
    typed.erase(typed.find_last_not_of(L' ') + 1);
    Profile draft = w->draft;
    if (typed != a.Name(a.config.profiles[i])) {
        if (!NameIsFree(typed, w->editName)) {
            Ask(a.T(L"Название не должно быть пустым или повторяться.", L"The name must not be empty or already used."), MB_ICONWARNING);
            return false;
        }
        draft.name = Narrow(typed);
        draft.preset.clear();   // переименованный профиль больше не переводится
    }
    Config next = a.config;
    next.profiles[i] = draft;
    if (next.active == w->editName) next.active = draft.name;
    if (!Push(next, true)) return false;
    Edit(draft.name);
    return true;
}

// false — пользователь передумал или сохранить не получилось.
bool ConfirmUnsaved() {
    if (!w->dirty) return true;
    int answer = Ask(w->app->T(L"Применить изменения профиля?", L"Apply changes to the profile?"), MB_YESNOCANCEL | MB_ICONQUESTION);
    if (answer == IDYES) return SaveDraft();
    if (answer == IDNO) { Edit(w->editName); return true; }
    return false;
}

void Select(const std::string& name) {
    if (name != w->editName && !ConfirmUnsaved()) return;
    App& a = *w->app;
    if (name != w->editName) Edit(name);
    if (a.config.active == name && !a.paused) return;
    Config next = a.config;
    next.active = name;
    a.paused = false;
    Push(next, true);
}

void Create(bool copy) {
    App& a = *w->app;
    if (!ConfirmUnsaved() || (int)a.config.profiles.size() >= Config::MaxProfiles) return;
    Profile p;
    if (copy && w->editing) p = w->draft;
    else p.cpu = {{45, 30}, {60, 40}, {70, 55}, {80, 80}, {87, 100}};
    p.preset.clear();
    std::wstring name;
    int n = 1;
    do name = std::wstring(a.T(L"Профиль ", L"Profile ")) + std::to_wstring(n++); while (!NameIsFree(name, ""));
    p.name = Narrow(name);
    Config next = a.config;
    next.profiles.push_back(p);
    next.active = p.name;
    a.paused = false;
    if (!Push(next, true)) return;
    Edit(p.name);
    SetFocus(w->edit);
    SendMessageW(w->edit, EM_SETSEL, 0, -1);
}

void Remove() {
    App& a = *w->app;
    int i = a.config.Find(w->editName);
    if (i < 0) return;
    std::wstring question = std::wstring(a.T(L"Удалить профиль «", L"Delete profile “")) + a.Name(a.config.profiles[i]) + a.T(L"»?", L"”?");
    if (Ask(question.c_str(), MB_YESNO | MB_ICONQUESTION) != IDYES) return;
    Config next = a.config;
    next.profiles.erase(next.profiles.begin() + i);
    if (next.active == w->editName) next.active.clear();
    w->dirty = false;
    if (Push(next, true)) Edit(next.active);
}

void ToggleAutoStart() {
    try { if (w->autoStart) autostart::Disable(); else autostart::Enable(); }
    catch (const std::exception& ex) {
        Log("Error", std::string("Автозапуск: ") + ex.what());
        Ask((std::wstring(w->app->T(L"Не удалось изменить автозапуск: ", L"Could not change autostart: ")) + Wide(ex.what())).c_str(), MB_ICONERROR);
    }
    w->autoStart = autostart::IsEnabled();
    Redraw();
}

// Снимок окна с примерными показаниями; железо и настройки не трогаются. Открытое окно не меняется.
bool Shot(const App& app, Config config, const std::wstring& path, int gpu, bool dark, float scale, bool changed) {
    App demo = app;
    demo.config = config;
    demo.status = {};
    demo.status.telemetry = Telemetry{68, gpu, 3060, 3075};
    demo.paused = false;
    demo.SetLanguage();
    Window* real = w;
    Window shot;
    w = &shot;
    shot.app = &demo;
    shot.offscreen = true;
    shot.dark = dark;
    shot.c = Theme(dark);
    UseSystemAccent(shot.c, dark);
    Edit(config.active);
    if (changed && shot.editing) shot.dirty = true;
    CLSID png;
    CLSIDFromString(L"{557CF406-1A04-11D3-9A73-0000F81EF32E}", &png);
    bool ok;
    {
        Bitmap bmp((int)(Width * scale), (int)(Height * scale), PixelFormat24bppRGB);   // без альфа-канала файл меньше
        Graphics g(&bmp);
        g.ScaleTransform(scale, scale);
        Paint(g);
        ok = bmp.Save(path.c_str(), &png, nullptr) == Ok;
    }
    w = real;
    return ok;
}

// Справка: страница из ресурсов exe и свежие снимки окна на языке и в теме пользователя.
void ShowHelp() {
    App& a = *w->app;
    CreateDirectoryW(HelpDir().c_str(), nullptr);
    std::wstring page = HelpDir() + L"\\help.html";
    try {
        Config demo = ParseConfig(Resource(2));
        demo.language = a.en ? "en" : "ru";
        demo.active = demo.profiles.size() > 1 ? demo.profiles[1].name : "";
        bool ok = Shot(a, demo, HelpDir() + L"\\help.png", 52, w->dark, 1.25f, true);
        demo.active.clear();
        ok = Shot(a, demo, HelpDir() + L"\\help-stock.png", 52, w->dark, 1.0f, false) && ok;
        std::string html = Resource(a.en ? 5 : 4);
        auto Put = [&](const std::string& key, const std::string& value) {
            size_t at = html.find(key);
            if (at != std::string::npos) html.replace(at, key.size(), value);
        };
        char accent[8];
        snprintf(accent, sizeof accent, "#%02x%02x%02x", w->c.accent.GetR(), w->c.accent.GetG(), w->c.accent.GetB());
        Put("{{THEME}}", w->dark ? "dark" : "light");
        Put("{{ACCENT}}", accent);
        Put("{{CSS}}", Resource(6));
        WriteText(page, html);
        if (!ok) Log("Warning", "Справка: не удалось сохранить снимок окна");
        // Программа работает с правами администратора, а браузер должен открыться обычным: через Проводник.
        wchar_t windows[MAX_PATH];
        GetWindowsDirectoryW(windows, MAX_PATH);
        if (Run(std::wstring(windows) + L"\\explorer.exe", L"\"" + page + L"\"", false) == (DWORD)-1)
            throw std::runtime_error("не удалось запустить Проводник");
    } catch (const std::exception& ex) {
        Log("Error", std::string("Справка: ") + ex.what());
        Ask(a.T(L"Не удалось открыть справку.", L"Could not open the help page."), MB_ICONWARNING);
    }
}

void Command(int id) {
    if (!w || w->modal) return;
    App& a = *w->app;
    if (id >= Stock && id < FirstProfile + Config::MaxProfiles) {
        int i = id - FirstProfile;
        if (i < (int)a.config.profiles.size()) Select(i < 0 ? std::string() : std::string(a.config.profiles[i].name));
    }
    switch (id) {
    case LangRu: case LangEn: {
        Config next = a.config;
        next.language = id == LangEn ? "en" : "ru";
        if (Push(next, false) && !w->dirty) ShowName();
        break;
    }
    case New: Create(false); break;
    case Copy: if (w->editing) Create(true); break;
    case Delete: Remove(); break;
    case Save: SaveDraft(); break;
    case Undo: Edit(w->editName); break;
    case AutoStart: ToggleAutoStart(); break;
    case Exit: if (ConfirmUnsaved()) { w->dirty = false; ExitApp(a); } break;
    case Help: ShowHelp(); break;
    case Tray: CloseWindow(false); break;
    }
    Redraw();
}

// ------------------------------------------------------------ мышь и клавиатура
PointF Logical(LPARAM l) { return PointF(GET_X_LPARAM(l) / w->scale, GET_Y_LPARAM(l) / w->scale); }

int HitButton(PointF m) {
    for (auto& h : w->hot)
        if (h.enabled && h.r.Contains(m)) return h.id;
    return None;
}
int HitPoint(PointF m) {
    if (!w->editing) return -1;
    int best = -1;
    float dist = 14;
    const CurveT& c = Shown();
    for (int i = 0; i < (int)c.size(); i++) {
        PointF at = Map((float)c[i].t, (float)c[i].d);
        float d = std::hypot(at.X - m.X, at.Y - m.Y);
        if (d < dist) { dist = d; best = i; }
    }
    return best;
}
int TempAt(PointF m) { return (int)std::lround(std::clamp(MinT + (m.X - Graph.X) / Graph.Width * (MaxT - MinT), (float)MinT, (float)MaxT)); }
int DutyAt(PointF m) { return (int)std::lround((1 - (m.Y - Graph.Y) / Graph.Height) * 100); }

void MouseMove(PointF m) {
    TRACKMOUSEEVENT track{sizeof track, TME_LEAVE, w->hwnd, 0};
    TrackMouseEvent(&track);
    if (w->drag) {
        MovePoint(Shown(), w->selected, TempAt(m), DutyAt(m), w->app->config.safety.minDuty);
        w->dirty = true;
        Redraw();
        return;
    }
    int button = HitButton(m), point = HitPoint(m);
    if (button != w->hover || point != w->hoverPoint) {
        w->hover = button;
        w->hoverPoint = point;
        Redraw();
    }
}

void MouseDown(PointF m, bool twice) {
    SetFocus(w->hwnd);
    w->pressed = HitButton(m);
    if (w->pressed == None && w->editing) {
        w->selected = HitPoint(m);
        if (w->selected >= 0) { w->drag = true; SetCapture(w->hwnd); }
        else if (twice && Graph.Contains(m)) {
            w->selected = AddPoint(Shown(), TempAt(m), DutyAt(m), w->app->config.safety.minDuty);
            if (w->selected >= 0) w->dirty = true;
        }
    }
    Redraw();
}

void RightDown(PointF m) {
    if (!w->editing || w->drag) return;
    if (RemovePoint(Shown(), HitPoint(m))) { w->selected = w->hoverPoint = -1; w->dirty = true; Redraw(); }
}

void Key(WPARAM key) {
    if (!w->editing || w->selected < 0 || w->selected >= (int)Shown().size()) return;
    CurveT& c = Shown();
    Point pt = c[w->selected];
    int minDuty = w->app->config.safety.minDuty;
    if (key == VK_LEFT) MovePoint(c, w->selected, pt.t - 1, pt.d, minDuty);
    else if (key == VK_RIGHT) MovePoint(c, w->selected, pt.t + 1, pt.d, minDuty);
    else if (key == VK_UP) MovePoint(c, w->selected, pt.t, pt.d + 1, minDuty);
    else if (key == VK_DOWN) MovePoint(c, w->selected, pt.t, pt.d - 1, minDuty);
    else if (key == VK_DELETE) { if (!RemovePoint(c, w->selected)) return; w->selected = -1; }
    else return;
    w->dirty = true;
    Redraw();
}

// ------------------------------------------------------------ окно
bool DarkMode() {
    DWORD light = 1, n = sizeof light;
    RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize", L"AppsUseLightTheme",
                 RRF_RT_REG_DWORD, nullptr, &light, &n);
    return light == 0;
}

void ApplyTheme() {
    w->dark = DarkMode();
    w->c = Theme(w->dark);
    UseSystemAccent(w->c, w->dark);
    BOOL dark = w->dark;
    DwmSetWindowAttribute(w->hwnd, 20, &dark, sizeof dark);   // тёмный заголовок
    if (w->editBrush) DeleteObject(w->editBrush);
    w->editBrush = CreateSolidBrush(w->c.card.ToCOLORREF());
}

void Layout() {
    if (w->editFont) DeleteObject(w->editFont);
    w->editFont = CreateFontW(-(int)std::lround(15 * w->scale), 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Segoe UI");
    SendMessageW(w->edit, WM_SETFONT, (WPARAM)w->editFont, TRUE);
    auto S = [](float v) { return (int)std::lround(v * w->scale); };
    MoveWindow(w->edit, S(42), S(268), S(174), S(21), TRUE);
}

void OnPaint() {
    PAINTSTRUCT ps;
    HDC dc = BeginPaint(w->hwnd, &ps);
    RECT rc;
    GetClientRect(w->hwnd, &rc);
    HDC mem = CreateCompatibleDC(dc);
    HBITMAP bmp = CreateCompatibleBitmap(dc, rc.right, rc.bottom);
    HGDIOBJ old = SelectObject(mem, bmp);
    {
        Graphics g(mem);
        g.ScaleTransform(w->scale, w->scale);
        Paint(g);
    }
    BitBlt(dc, 0, 0, rc.right, rc.bottom, mem, 0, 0, SRCCOPY);
    SelectObject(mem, old);
    DeleteObject(bmp);
    DeleteDC(mem);
    EndPaint(w->hwnd, &ps);
}

LRESULT Handle(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_PAINT: OnPaint(); return 0;
    case WM_ERASEBKGND: return 1;
    case WM_MOUSEMOVE: MouseMove(Logical(lp)); return 0;
    case WM_MOUSELEAVE: w->hover = None; w->hoverPoint = -1; Redraw(); return 0;
    case WM_LBUTTONDOWN: MouseDown(Logical(lp), false); return 0;
    case WM_LBUTTONDBLCLK: MouseDown(Logical(lp), true); return 0;
    case WM_LBUTTONUP: {
        int pressed = w->pressed;
        w->pressed = None;
        if (w->drag) { w->drag = false; ReleaseCapture(); Redraw(); return 0; }
        if (pressed != None && HitButton(Logical(lp)) == pressed) Command(pressed);
        return 0;
    }
    case WM_CAPTURECHANGED: w->drag = false; return 0;
    case WM_RBUTTONDOWN: RightDown(Logical(lp)); return 0;
    case WM_KEYDOWN: Key(wp); return 0;
    case WM_SETCURSOR:
        if (LOWORD(lp) == HTCLIENT && (HWND)wp == hwnd && (w->hover != None || w->hoverPoint >= 0)) {
            SetCursor(LoadCursor(nullptr, IDC_HAND));
            return TRUE;
        }
        break;
    case WM_COMMAND:
        if ((HWND)lp == w->edit && HIWORD(wp) == EN_CHANGE && !w->loading) { w->dirty = true; Redraw(); }
        return 0;
    case WM_CTLCOLOREDIT:
        SetTextColor((HDC)wp, w->c.text.ToCOLORREF());
        SetBkColor((HDC)wp, w->c.card.ToCOLORREF());
        return (LRESULT)w->editBrush;
    case WM_APP + 1: Command((int)wp); return 0;   // для автопроверки (обычным процессам Windows это сообщение не пропустит)
    case WM_SETTINGCHANGE: ApplyTheme(); Redraw(); InvalidateRect(w->edit, nullptr, TRUE); return 0;
    case WM_DPICHANGED: {
        w->scale = HIWORD(wp) / 96.0f;
        RECT* r = (RECT*)lp;
        SetWindowPos(hwnd, nullptr, r->left, r->top, r->right - r->left, r->bottom - r->top, SWP_NOZORDER | SWP_NOACTIVATE);
        Layout();
        Redraw();
        return 0;
    }
    case WM_SIZE: if (wp != SIZE_MINIMIZED) RefreshNow(*w->app); return 0;
    case WM_CLOSE: CloseWindow(false); return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

LRESULT CALLBACK WindowProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (!w || w->hwnd != hwnd) return DefWindowProcW(hwnd, msg, wp, lp);
    try { return Handle(hwnd, msg, wp, lp); }
    catch (const std::exception& ex) { Log("Error", ex.what()); return 0; }
}

void StartGdi() {
    if (!gdiToken) { GdiplusStartupInput in; GdiplusStartup(&gdiToken, &in, nullptr); }
}

// Заголовки MinGW запоминают StringFormat::GenericTypographic() в глобальной переменной.
// Перед выгрузкой GDI+ объект нужно удалить и забыть, иначе при повторном открытии окна будет сбой.
void StopGdi() {
    if (!gdiToken) return;
    delete static_cast<StringFormat*>(_GdipStringFormatCachedGenericTypographic);
    _GdipStringFormatCachedGenericTypographic = nullptr;
    GdiplusShutdown(gdiToken);
    gdiToken = 0;
}

}  // namespace

bool WindowVisible() { return w && w->hwnd && !IsIconic(w->hwnd); }

void OpenWindow(App& app) {
    if (w) {
        ShowWindow(w->hwnd, IsIconic(w->hwnd) ? SW_RESTORE : SW_SHOW);
        SetForegroundWindow(w->hwnd);
        return;
    }
    StartGdi();
    HINSTANCE instance = GetModuleHandleW(nullptr);
    static bool registered = false;
    if (!registered) {
        WNDCLASSEXW wc{};
        wc.cbSize = sizeof wc;
        wc.style = CS_DBLCLKS;
        wc.lpfnWndProc = WindowProc;
        wc.hInstance = instance;
        wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
        wc.hIcon = LoadIconW(instance, MAKEINTRESOURCEW(1));
        wc.lpszClassName = L"AorusFanControl.Window";
        RegisterClassExW(&wc);
        registered = true;
    }
    w = new Window;
    w->app = &app;
    POINT cursor;
    GetCursorPos(&cursor);
    MONITORINFO mi{};
    mi.cbSize = sizeof mi;
    GetMonitorInfoW(MonitorFromPoint(cursor, MONITOR_DEFAULTTOPRIMARY), &mi);
    w->scale = GetDpiForSystem() / 96.0f;
    w->scale = std::min(w->scale, (mi.rcWork.bottom - mi.rcWork.top - 60.0f) / Height);
    DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX | WS_CLIPCHILDREN;
    RECT r{0, 0, (LONG)std::lround(Width * w->scale), (LONG)std::lround(Height * w->scale)};
    AdjustWindowRectExForDpi(&r, style, FALSE, 0, GetDpiForSystem());
    int width = r.right - r.left, height = r.bottom - r.top;
    w->hwnd = CreateWindowExW(0, L"AorusFanControl.Window", L"Master 16 fanctrl", style,
        (mi.rcWork.left + mi.rcWork.right - width) / 2, std::max(mi.rcWork.top, (mi.rcWork.top + mi.rcWork.bottom - height) / 2),
        width, height, nullptr, nullptr, instance, nullptr);
    w->edit = CreateWindowExW(0, L"EDIT", L"", WS_CHILD | ES_AUTOHSCROLL, 0, 0, 10, 10, w->hwnd, nullptr, instance, nullptr);
    SendMessageW(w->edit, EM_SETLIMITTEXT, Config::MaxName, 0);
    ApplyTheme();
    Layout();
    w->autoStart = autostart::IsEnabled();
    Edit(app.config.active);
    ShowWindow(w->hwnd, SW_SHOW);
    SetForegroundWindow(w->hwnd);
    RefreshNow(app);
}

void CloseWindow(bool force) {
    if (!w || (w->modal && !force)) return;
    if (!force && !ConfirmUnsaved()) return;
    Window* old = w;
    w = nullptr;                 // оконная процедура больше не обращается к состоянию
    DestroyWindow(old->hwnd);    // дочернее поле ввода уничтожается вместе с окном
    if (old->editFont) DeleteObject(old->editFont);
    if (old->editBrush) DeleteObject(old->editBrush);
    delete old;
    StopGdi();
}

void UpdateWindow(App&) { if (WindowVisible()) Redraw(); }

void SyncWindow(App& app) {
    if (!w) return;
    if (!w->dirty && !w->modal) Edit(app.config.active);
    Redraw();
}

bool IsWindowMessage(MSG& msg) {
    if (!w || msg.message != WM_KEYDOWN || (msg.hwnd != w->hwnd && msg.hwnd != w->edit)) return false;
    if (msg.wParam == VK_F1) {
        if (!(msg.lParam & (1 << 30))) Command(Help);   // удержание клавиши не открывает много вкладок
        return true;
    }
    // Enter и Esc в поле имени.
    if (msg.hwnd != w->edit) return false;
    if (msg.wParam == VK_RETURN) { SaveDraft(); return true; }
    if (msg.wParam == VK_ESCAPE) { Edit(w->editName); return true; }
    return false;
}

// Снимки для проверки вёрстки.
bool RenderPreview(App& app, const std::wstring& folder) {
    StartGdi();
    CreateDirectoryW(folder.c_str(), nullptr);
    struct Case { const wchar_t* file; const char* lang; bool dark; const char* profile; int gpu; bool changed; };
    bool ok = true;
    for (const Case& k : {Case{L"ru-dark", "ru", true, "Игровой", 46, false}, Case{L"en-light", "en", false, "Тихий", 0, true},
                          Case{L"ru-hot-gpu", "ru", true, "Игровой", 86, false}, Case{L"ru-stock", "ru", true, "", 52, false}}) {
        Config config = app.config;
        config.language = k.lang;
        config.active = k.profile;
        ok = Shot(app, config, folder + L"\\" + k.file + L".png", k.gpu, k.dark, 1.5f, k.changed) && ok;
    }
    return ok;
}

}  // namespace afc
