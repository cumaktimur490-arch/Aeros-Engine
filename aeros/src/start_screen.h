#pragma once
// =====================================================
// v1.34.0 — ГЛАВНОЕ МЕНЮ приложения (стартовый экран).
//
// Что это. Полноэкранный экран, который встречает пользователя при запуске:
// крупные кнопки настоящих действий (открыть модель, демо-тела, загрузить
// исследование, настройки), список недавних моделей и краткая справка по
// горячим клавишам. Это не «заставка»: каждый элемент вызывает тот же код,
// что и меню/дерево, никаких заглушек.
//
// Почему отдельный модуль, а не часть cae_ui.h. Экран не зависит от оболочки
// CAD/CAE: ему нужны только действия (открыть/загрузить/выйти) и состояние
// приложения. Здесь же лежит таблица действий — `startScreenPerform()` —
// чтобы поведение кнопок можно было проверить headless-тестом без отрисовки.
//
// ВЗАИМОДЕЙСТВИЕ С ДВИЖКОМ:
//   * ESC закрывает экран (input.cpp), а не программу;
//   * пока экран открыт, хоткеи движка не срабатывают (aeroStartScreen);
//   * состояние «показывать при запуске» сохраняется в настройках
//     (aeroStartScreenOnStartup);
//   * экран открывается снова из меню «Файл → Главное меню».
// =====================================================

#include <cstdio>
#include <string>
#include <vector>

#include "imgui.h"

#include "globals.h"
#include "lang.h"
#include "model.h"
#include "stl_loader.h"
#include "ui_layout.h"
#include "aero_ui_theme.h"
#include "debug_log.h"
#include "recent_files.h"
#include "demo_geometry.h"
#include "hotkeys.h"   // v1.34.0 — единая таблица клавиш (сводка и полная справка)
#include "version.h"

// cae_ui.h подключается вызывающим кодом (ui.cpp) ДО этого заголовка: экран
// пользуется caeLog/caeSyncGeometry/caeSaveStudy/caeLoadStudy. Отдельный
// include здесь создал бы цикл (cae_ui.h → start_screen.h → cae_ui.h).

namespace startscreen {

// -----------------------------------------------------
// Можно ли просто ЗАКРЫТЬ главное меню (Esc).
//
// Если геометрия уже загружена (модель/демо-тело/исследование), за экраном есть
// что показать — закрываем. Если модели нет, закрытие оставило бы пользователя
// в пустой оболочке без сцены; такой уход возможен только осознанно, кнопкой
// «Продолжить без модели» (Action::Continue).
// -----------------------------------------------------
inline bool canClose() { return !g_vertices.empty(); }


// -----------------------------------------------------
// Действия стартового экрана. Значения — то, что нажимает пользователь.
// -----------------------------------------------------
enum class Action {
    None = 0,
    OpenModel,      // диалог выбора STL
    DemoSphere,
    DemoWing,
    DemoAirship,
    LoadStudy,      // загрузить исследование (.study)
    Settings,       // перейти в раздел настроек
    Continue,       // закрыть экран, ничего не загружая
    Exit
};

inline const char* actionName(Action a) {
    switch (a) {
        case Action::OpenModel:   return "open-model";
        case Action::DemoSphere:  return "demo-sphere";
        case Action::DemoWing:    return "demo-wing";
        case Action::DemoAirship: return "demo-airship";
        case Action::LoadStudy:   return "load-study";
        case Action::Settings:    return "settings";
        case Action::Continue:    return "continue";
        case Action::Exit:        return "exit";
        case Action::None:        break;
    }
    return "none";
}

// Состояние экрана, переживающее кадры: последняя ошибка и путь последней
// открытой модели. Ошибка показывается прямо в экране, а не только в журнале:
// иначе «нажал и ничего не произошло» — самый частый вид непонятного отказа.
struct State {
    std::string lastError;
    std::string lastOpened;
    int  lastAction = 0;      // для теста и журнала
};
inline State& state() { static State s; return s; }

// Запомнить путь открытой модели в списке недавних (вызывается после успешной
// загрузки). Отдельная функция, чтобы её можно было проверить тестом.
inline void rememberModel(const std::string& path) {
    if (path.empty()) return;
    recentfiles::add(path, recentfiles::defaultPath(), 6);
    state().lastOpened = path;
}

// -----------------------------------------------------
// Выполнить действие. Возвращает true, если экран нужно закрыть.
//
// ВАЖНО: здесь нет ни одного «пустого» обработчика. Если действие не может
// быть выполнено (нет файла, отмена в диалоге, ошибка чтения), экран остаётся
// открытым и показывает причину — пользователь видит, что произошло.
// -----------------------------------------------------
inline bool perform(Action a, UiLayoutState& st) {
    state().lastAction = (int)a;
    state().lastError.clear();

    switch (a) {
        case Action::None:
            return false;

        case Action::Continue:
            debugLogAction("главное меню", "продолжение без загрузки модели");
            return true;

        case Action::Exit:
            debugLogAction("главное меню", "выход из программы");
            aeroExitRequested = true;
            return true;

        case Action::Settings:
            // Раздел «Общие и язык» в дереве модели (идентификатор 1).
            st.workspace = 0;
            uiSelectedLeaf = 1;
            debugLogAction("главное меню", "открыты настройки");
            return true;

        case Action::OpenModel: {
            std::string p = openFileDialog();
            if (p.empty()) {
                state().lastError = _TR("No file selected", "Файл не выбран");
                return false;
            }
            if (!loadModel(p)) {
                state().lastError = std::string(_TR("Failed to load: ", "Не удалось открыть: ")) + p;
                caeLog(2, "геометрия", "не удалось загрузить модель: %s", p.c_str());
                return false;
            }
            rememberModel(p);
            caeLog(0, "геометрия", "модель загружена: %s (вершин %d)", p.c_str(), modelVertexCount);
            caeSyncGeometry();
            st.workspace = 0;
            return true;
        }

        case Action::DemoSphere:
        case Action::DemoWing:
        case Action::DemoAirship: {
            const int kind = (a == Action::DemoSphere) ? (int)demogeom::Body::Sphere
                           : (a == Action::DemoWing)   ? (int)demogeom::Body::Wing
                                                       : (int)demogeom::Body::Airship;
            if (!loadDemoBody(kind)) {
                state().lastError = _TR("Failed to build the demo body", "Не удалось построить демо-тело");
                caeLog(2, "геометрия", "демо-тело не построено (вид %d)", kind);
                return false;
            }
            const char* name = (currentLanguage == Language::Russian)
                                   ? demogeom::nameRu((demogeom::Body)kind)
                                   : demogeom::nameEn((demogeom::Body)kind);
            caeLog(0, "геометрия", "загружено демо-тело «%s» (%d вершин)", name, modelVertexCount);
            caeSyncGeometry();
            state().lastOpened = std::string("demo:") + name;
            st.workspace = 0;
            return true;
        }

        case Action::LoadStudy: {
            std::string p = openFileDialog();
            if (p.empty()) {
                state().lastError = _TR("No file selected", "Файл не выбран");
                return false;
            }
            // v1.35.0 — путь уже выбран, второй диалог не нужен: раньше экран
            // спрашивал файл, а caeLoadStudy() спрашивал его ЕЩЁ РАЗ.
            if (!caeLoadStudyPath(p)) {
                state().lastError = std::string(_TR("Failed to load study: ", "Не удалось открыть исследование: ")) + p;
                return false;
            }
            st.workspace = 1;
            return true;
        }
    }
    return false;
}

// Открыть список недавних моделей: путь передаётся в loadModel напрямую.
inline bool openRecent(const std::string& path, UiLayoutState& st) {
    state().lastError.clear();
    if (path.empty()) return false;
    if (!loadModel(path)) {
        state().lastError = std::string(_TR("Failed to load: ", "Не удалось открыть: ")) + path;
        caeLog(2, "геометрия", "не удалось открыть недавнюю модель: %s", path.c_str());
        // Битый/удалённый путь убираем из списка, иначе он останется навсегда.
        // v1.35.0 — раньше здесь вызывался add(), то есть запись не удалялась,
        // а добавлялась заново; теперь есть remove().
        recentfiles::remove(path, recentfiles::defaultPath());
        return false;
    }
    rememberModel(path);
    caeLog(0, "геометрия", "модель загружена: %s (вершин %d)", path.c_str(), modelVertexCount);
    caeSyncGeometry();
    st.workspace = 0;
    return true;
}

// -----------------------------------------------------
// Отрисовка. Экран занимает всё окно и рисуется ПОВЕРХ оболочки, поэтому
// нижележащие панели не перехватывают мышь.
// -----------------------------------------------------
inline void draw(UiLayoutState& st) {
    if (!aeroStartScreen) return;

    ImGuiIO& io = ImGui::GetIO();
    const ImVec2 screen = io.DisplaySize;
    const float W = (screen.x > 320.0f) ? screen.x : 800.0f;
    const float H = (screen.y > 240.0f) ? screen.y : 600.0f;
    const float scale = (st.fontScale > 0.5f) ? st.fontScale : 1.0f;

    const aeroui::ThemePalette& pal = aeroui::themePalette(st.theme);
    ImGui::SetNextWindowPos(ImVec2(0, 0));
    ImGui::SetNextWindowSize(ImVec2(W, H));
    ImGui::PushStyleColor(ImGuiCol_WindowBg, pal.bgCanvas);
    ImGui::PushStyleColor(ImGuiCol_ChildBg, pal.bgPanel);
    ImGui::PushStyleColor(ImGuiCol_Border, pal.border);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 0.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
    const ImGuiWindowFlags flags = ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize |
                                   ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoCollapse |
                                   ImGuiWindowFlags_NoSavedSettings |
                                   ImGuiWindowFlags_NoBringToFrontOnFocus;

    if (ImGui::Begin("##AerosMainMenu", nullptr, flags)) {
        ImGui::SetWindowFontScale(scale);

        const float padOuter = 16.0f * scale;
        const float cardW = std::min(W - padOuter * 2.0f, 840.0f * scale);
        const float cardH = std::min(H - padOuter * 2.0f, 430.0f * scale);
        const float startX = std::max(padOuter, (W - cardW) * 0.5f);
        const float startY = std::max(padOuter, (H - cardH) * 0.5f);

        ImGui::SetCursorPos(ImVec2(startX, startY));
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(18.0f * scale, 16.0f * scale));
        ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, 4.0f);
        ImGui::PushStyleColor(ImGuiCol_ChildBg, pal.bgPanel);
        if (ImGui::BeginChild("##startCard", ImVec2(cardW, cardH), true)) {
            const float innerW = ImGui::GetContentRegionAvail().x;

            // ----- Header bar -----
            {
                const ImVec2 hdrStart = ImGui::GetCursorPos();
                ImGui::PushStyleColor(ImGuiCol_Text, pal.textPrimary);
                ImGui::SetWindowFontScale(scale * 1.45f);
                ImGui::TextUnformatted("Aeros Engine");
                ImGui::SetWindowFontScale(scale);
                ImGui::PopStyleColor();
                ImGui::SameLine(0.0f, 10.0f * scale);
                ImGui::SetCursorPosY(hdrStart.y + 5.0f * scale);
                ImGui::TextColored(pal.textMuted, "v%s  ·  CAD / CFD (LBM) / FEM", AEROS_VERSION_STRING);

                // Right-aligned compact Theme & Language switchers
                const char* themeLbl = (st.theme == aeroui::ThemeParaViewLight)
                                           ? _TR("Light", "Светл.")
                                           : _TR("Dark", "Тёмн.");
                const char* langLbl = (currentLanguage == Language::Russian) ? "RU" : "EN";
                const float fpadX = ImGui::GetStyle().FramePadding.x;
                const float btnW = ImGui::CalcTextSize(themeLbl).x + fpadX * 2.0f;
                const float langW = ImGui::CalcTextSize(langLbl).x + fpadX * 2.0f;
                ImGui::SameLine(hdrStart.x + innerW - btnW - langW - 6.0f * scale);
                ImGui::SetCursorPosY(hdrStart.y + 2.0f * scale);
                if (ImGui::SmallButton(themeLbl)) {
                    const int nt = (st.theme == aeroui::ThemeGraphiteDark)
                                       ? aeroui::ThemeParaViewLight
                                       : aeroui::ThemeGraphiteDark;
                    st.theme = nt;
                    uiTheme = nt;
                    aeroui::applyTheme(nt);
                    bgColor = aeroui::themePalette(nt).suggestedViewportBg;
                }
                ImGui::SameLine(0.0f, 6.0f * scale);
                if (ImGui::SmallButton(langLbl)) {
                    currentLanguage = (currentLanguage == Language::Russian)
                                          ? Language::English
                                          : Language::Russian;
                }
            }

            ImGui::Spacing();
            ImGui::Separator();
            ImGui::Spacing();

            const float footerH = ImGui::GetFrameHeightWithSpacing() * 2.1f + 10.0f * scale;
            const float bodyH = std::max(100.0f * scale, ImGui::GetContentRegionAvail().y - footerH);
            const bool twoCols = (innerW > 560.0f * scale);
            const float gap = 12.0f * scale;
            const float leftW = twoCols ? (innerW - gap) * 0.48f : innerW;
            const float rightW = twoCols ? (innerW - gap - leftW) : innerW;
            const float rowH = 30.0f * scale;

            // ----- Left panel: Actions -----
            ImGui::PushStyleColor(ImGuiCol_ChildBg, pal.bgCanvas);
            ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(12.0f * scale, 12.0f * scale));
            if (ImGui::BeginChild("##startActions", ImVec2(leftW, twoCols ? bodyH : bodyH * 0.52f), true)) {
                ImGui::TextColored(pal.textMuted, "%s", _TR("OPEN OR CREATE", "ОТКРЫТЬ ИЛИ НАЧАТЬ"));
                ImGui::Spacing();

                // Primary action (accent)
                ImGui::PushStyleColor(ImGuiCol_Button, pal.accent);
                ImGui::PushStyleColor(ImGuiCol_ButtonHovered, pal.accentHover);
                ImGui::PushStyleColor(ImGuiCol_ButtonActive, pal.accentActive);
                ImGui::PushStyleColor(ImGuiCol_Text, pal.textOnAccent);
                const bool openPressed = ImGui::Button(_TR("Open STL Model…", "Открыть модель STL…"),
                                                       ImVec2(-1.0f, rowH + 2.0f * scale));
                ImGui::PopStyleColor(4);
                if (ImGui::IsItemHovered())
                    ImGui::SetTooltip("%s", _TR("Load an STL mesh and build the simulation grid (Ctrl+O)",
                                                "Загрузить STL и построить расчётную сетку (Ctrl+O)"));
                if (openPressed && perform(Action::OpenModel, st)) aeroStartScreen = false;

                if (ImGui::Button(_TR("Load CAE Study…", "Загрузить исследование…"), ImVec2(-1.0f, rowH))) {
                    if (perform(Action::LoadStudy, st)) aeroStartScreen = false;
                }
                if (ImGui::IsItemHovered())
                    ImGui::SetTooltip("%s", _TR("Open a saved .aerosproj study with setup and results",
                                                "Открыть сохранённый проект .aerosproj с настройками и результатами"));

                {
                    FILE* af = std::fopen("aeros_autosave.aerosproj", "rb");
                    if (af) {
                        std::fclose(af);
                        if (ImGui::Button(_TR("Restore Autosave…", "Восстановить автосохранение…"),
                                          ImVec2(-1.0f, rowH))) {
                            if (caeLoadStudyPath("aeros_autosave.aerosproj")) {
                                st.workspace = 1;
                                aeroStartScreen = false;
                            } else {
                                state().lastError = _TR("Autosave could not be opened",
                                                        "Автосохранение не открылось");
                            }
                        }
                    }
                }

                ImGui::Spacing();
                ImGui::Separator();
                ImGui::Spacing();
                ImGui::TextColored(pal.textMuted, "%s", _TR("SAMPLE GEOMETRIES", "ПРИМЕРЫ ГЕОМЕТРИИ"));
                ImGui::Spacing();

                const float availBtnW = ImGui::GetContentRegionAvail().x;
                const float demoGap = 6.0f * scale;
                const float demoW = (availBtnW - demoGap * 2.0f) / 3.0f;
                if (ImGui::Button(_TR("Sphere", "Сфера"), ImVec2(demoW, rowH))) {
                    if (perform(Action::DemoSphere, st)) aeroStartScreen = false;
                }
                if (ImGui::IsItemHovered())
                    ImGui::SetTooltip("%s", _TR("Unit sphere — canonical drag & wake benchmark",
                                                "Сфера — классический эталон обтекания и следа"));
                ImGui::SameLine(0.0f, demoGap);
                if (ImGui::Button(_TR("Wing", "Крыло"), ImVec2(demoW, rowH))) {
                    if (perform(Action::DemoWing, st)) aeroStartScreen = false;
                }
                if (ImGui::IsItemHovered())
                    ImGui::SetTooltip("%s", _TR("Thin wing 2.4 × 0.18 × 6.0 m — lift & tip vortices",
                                                "Тонкое крыло 2.4 × 0.18 × 6.0 м — подъёмная сила и концевые вихри"));
                ImGui::SameLine(0.0f, demoGap);
                if (ImGui::Button(_TR("Airship", "Дирижабль"), ImVec2(demoW, rowH))) {
                    if (perform(Action::DemoAirship, st)) aeroStartScreen = false;
                }
                if (ImGui::IsItemHovered())
                    ImGui::SetTooltip("%s", _TR("Streamlined body 8.0 × 1.4 × 1.4 m",
                                                "Обтекаемый корпус 8.0 × 1.4 × 1.4 м"));

                ImGui::Spacing();
                if (ImGui::Button(_TR("Settings", "Настройки"), ImVec2(-1.0f, rowH * 0.9f))) {
                    if (perform(Action::Settings, st)) aeroStartScreen = false;
                }

                if (!state().lastError.empty()) {
                    ImGui::Spacing();
                    ImGui::PushStyleColor(ImGuiCol_Text, pal.errCol);
                    ImGui::TextWrapped("%s", state().lastError.c_str());
                    ImGui::PopStyleColor();
                }
            }
            ImGui::EndChild();
            ImGui::PopStyleVar();
            ImGui::PopStyleColor();

            if (twoCols) ImGui::SameLine(0.0f, gap);
            else ImGui::Spacing();

            // ----- Right panel: Recent & Shortcuts -----
            ImGui::PushStyleColor(ImGuiCol_ChildBg, pal.bgCanvas);
            ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(12.0f * scale, 12.0f * scale));
            if (ImGui::BeginChild("##startRight", ImVec2(rightW, twoCols ? bodyH : bodyH * 0.45f), true)) {
                const float rightTextRight = ImGui::GetCursorPosX() + ImGui::GetContentRegionAvail().x - 4.0f;
                const std::vector<std::string> recent = recentfiles::load(recentfiles::defaultPath(), 6);

                ImGui::TextColored(pal.textMuted, "%s", _TR("RECENT MODELS", "НЕДАВНИЕ МОДЕЛИ"));
                if (!recent.empty()) {
                    const char* clrLbl = _TR("Clear", "Очистить");
                    const float clrW = ImGui::CalcTextSize(clrLbl).x + ImGui::GetStyle().FramePadding.x * 2.0f;
                    ImGui::SameLine(ImGui::GetCursorPosX() + ImGui::GetContentRegionAvail().x - clrW);
                    if (ImGui::SmallButton(clrLbl)) {
                        recentfiles::clear(recentfiles::defaultPath());
                        debugLogAction("главное меню", "список недавних моделей очищен");
                    }
                }
                ImGui::Spacing();

                if (recent.empty()) {
                    ImGui::TextDisabled("%s", _TR("No recent models yet.", "Список недавних моделей пуст."));
                } else {
                    for (size_t i = 0; i < recent.size(); ++i) {
                        const std::string label = recentfiles::shortName(recent[i]);
                        ImGui::PushID((int)i);
                        if (ImGui::Selectable(label.c_str(), false, 0, ImVec2(0.0f, 22.0f * scale))) {
                            if (openRecent(recent[i], st)) aeroStartScreen = false;
                        }
                        if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", recent[i].c_str());
                        ImGui::PopID();
                    }
                }

                const std::vector<std::string> recentStudies = recentfiles::load(recentfiles::studiesPath(), 4);
                if (!recentStudies.empty()) {
                    ImGui::Spacing();
                    ImGui::Separator();
                    ImGui::Spacing();
                    ImGui::TextColored(pal.textMuted, "%s", _TR("RECENT STUDIES", "НЕДАВНИЕ ИССЛЕДОВАНИЯ"));
                    ImGui::Spacing();
                    for (size_t i = 0; i < recentStudies.size(); ++i) {
                        const std::string label = recentfiles::shortName(recentStudies[i]);
                        ImGui::PushID((int)(100 + i));
                        if (ImGui::Selectable(label.c_str(), false, 0, ImVec2(0.0f, 22.0f * scale))) {
                            if (caeLoadStudyPath(recentStudies[i])) {
                                st.workspace = 1;
                                aeroStartScreen = false;
                            } else {
                                state().lastError = std::string(_TR("Failed to open study: ", "Не удалось открыть исследование: ")) + recentStudies[i];
                                recentfiles::remove(recentStudies[i], recentfiles::studiesPath());
                            }
                        }
                        if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", recentStudies[i].c_str());
                        ImGui::PopID();
                    }
                }

                ImGui::Spacing();
                ImGui::Separator();
                ImGui::Spacing();
                ImGui::TextColored(pal.textMuted, "%s", _TR("SHORTCUTS", "ГОРЯЧИЕ КЛАВИШИ"));
                ImGui::Spacing();
                ImGui::PushTextWrapPos(rightTextRight);
                ImGui::TextWrapped("%s", _TR(hotkeys::summaryEn(), hotkeys::summaryRu()));
                ImGui::PopTextWrapPos();
                ImGui::Spacing();
                ImGui::TextDisabled("%s", _TR("Full reference: Help → Keyboard shortcuts",
                                              "Полный список: Справка → Горячие клавиши"));
            }
            ImGui::EndChild();
            ImGui::PopStyleVar();
            ImGui::PopStyleColor();

            // ----- Footer bar -----
            ImGui::Spacing();
            ImGui::Separator();
            ImGui::Spacing();

            if (ImGui::IsKeyPressed(ImGuiKey_Enter, false) || ImGui::IsKeyPressed(ImGuiKey_KeypadEnter, false)) {
                if (perform(Action::OpenModel, st)) aeroStartScreen = false;
            }

            bool showOnStart = aeroStartScreenOnStartup;
            if (ImGui::Checkbox(_TR("Show on startup", "Показывать при запуске"), &showOnStart)) {
                aeroStartScreenOnStartup = showOnStart;
            }
            ImGui::SameLine();
            ImGui::TextDisabled("  %s", canClose()
                ? _TR("Enter: Open · Esc: Close", "Enter: Открыть · Esc: Закрыть")
                : _TR("Enter / Ctrl+O: Open STL", "Enter / Ctrl+O: Открыть STL"));

            const float exitW = 78.0f * scale;
            const float contW = 185.0f * scale;
            const float rightEdge = ImGui::GetCursorPosX() + ImGui::GetContentRegionAvail().x;
            if (rightEdge > contW + exitW + 24.0f * scale) {
                ImGui::SameLine(innerW - contW - exitW + 4.0f * scale);
            } else {
                ImGui::SameLine();
            }
            if (ImGui::Button(canClose() ? _TR("Return to Scene", "К сцене")
                                         : _TR("Continue Empty", "Пустая сцена"),
                              ImVec2(contW - 8.0f * scale, 0.0f))) {
                if (perform(Action::Continue, st)) aeroStartScreen = false;
            }
            ImGui::SameLine(0.0f, 6.0f * scale);
            if (ImGui::Button(_TR("Exit", "Выход"), ImVec2(exitW - 4.0f * scale, 0.0f))) {
                if (perform(Action::Exit, st)) aeroStartScreen = false;
            }
        }
        ImGui::EndChild();
        ImGui::PopStyleColor();
        ImGui::PopStyleVar(2);
    }
    ImGui::End();
    ImGui::PopStyleVar(3);
    ImGui::PopStyleColor(3);
}

}  // namespace startscreen
