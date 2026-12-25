// Состояние программы, общее для значка в трее и окна.
#pragma once
#include "platform.h"

namespace afc {

struct App {
    Config config;
    WmiFanController* wmi = nullptr;   // в режиме --preview железо не открывается
    FanEngine* engine = nullptr;
    Status status;
    bool paused = false, suspended = false, preview = false;
    bool en = false;
    std::wstring title = L"AORUS MASTER 16 BZH";

    const Profile* Active() const {
        int i = config.Find(config.active);
        return i < 0 ? nullptr : &config.profiles[i];
    }
    void SetLanguage() {
        en = config.language.empty() ? PRIMARYLANGID(GetUserDefaultUILanguage()) != LANG_RUSSIAN : config.language == "en";
    }
    const wchar_t* T(const wchar_t* ru, const wchar_t* eng) const { return en ? eng : ru; }
    // Встроенные профили переводятся, названия пользователя остаются как есть.
    std::wstring Name(const Profile& p) const {
        if (p.preset == "quiet") return T(L"Тихий", L"Quiet");
        if (p.preset == "gaming") return T(L"Игровой", L"Gaming");
        return Wide(p.name);
    }
    // Причины отказа приходят из ядра на русском.
    std::wstring Fault(const std::string& f) const {
        if (!en) return Wide(f);
        if (f == "нет достоверной температуры CPU") return L"no reliable CPU temperature";
        if (f == "запись в WMI не проходит") return L"WMI writes are failing";
        if (f == "вентиляторы не выполняют заданную мощность") return L"fans do not follow the requested power";
        return Wide(f);
    }
};

// main.cpp
void Commit(App& app, const Config& next, bool reapply);   // проверить, сохранить, применить
void ExitApp(App& app);
void RefreshNow(App& app);                                 // внеочередной опрос и новый интервал таймера

// ui.cpp
void OpenWindow(App& app);
void CloseWindow(bool force);
void UpdateWindow(App& app);          // пришли новые показания или сменился режим
void SyncWindow(App& app);            // профиль переключили из трея
bool WindowVisible();
bool IsWindowMessage(MSG& msg);
bool RenderPreview(App& app, const std::wstring& folder);

}  // namespace afc
