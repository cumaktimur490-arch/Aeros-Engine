#include "cae_ui.h"

#include <cstdio>
#include <cstdarg>
#include <cfloat>
#include <new>
#include <stdexcept>
#include <cstring>
#include <cmath>
#include <algorithm>

#include "model.h"
#include "demo_geometry.h"
#include "recent_files.h"
#include "hotkeys.h"
#include "open_url.h"
#include "stl_loader.h"
#include "vulkan_renderer.h"
#include "forces.h"
#include "lbm.h"
#include "timelapse.h"
#include "camera_benchmark.h"
#include "aero_ui_theme.h"

// -----------------------------------------------------
// Главное меню оболочки. Все пункты — реальные действия; неработающих режимов
// в меню нет (модальный/нестационарный анализы появятся, когда будут готовы).
// -----------------------------------------------------
std::function<void()>& caeLuaMenuHook() {
    static std::function<void()> hook;
    return hook;
}

void caeDrawMainMenu(UiLayoutState& st) {
    StudyProject& pr = studyProject();
    CaeViewState& v = caeView();

    if (ImGui::BeginMenuBar()) {
        // ---------- ФАЙЛ ----------
        if (ImGui::BeginMenu(_TR("File", "Файл"))) {
            if (ImGui::MenuItem(_TR("Open model (STL)…", "Открыть модель (STL)…"), "Ctrl+O")) {
                const std::string p = openFileDialog();
                if (p.empty()) caeLog(1, "геометрия", "файл не выбран — открытие отменено");
                else if (caeOpenModelPath(p)) { caeSyncGeometry(); st.workspace = 0; }
            }
            // v1.34.0 — демо-тела: посмотреть обтекание, не ища STL на диске.
            if (ImGui::BeginMenu(_TR("Demo bodies", "Демо-тела"))) {
                for (int k = 0; k < demogeom::count(); ++k) {
                    const char* nm = (currentLanguage == Language::Russian)
                                         ? demogeom::nameRu((demogeom::Body)k)
                                         : demogeom::nameEn((demogeom::Body)k);
                    if (ImGui::MenuItem(nm, nullptr)) {
                        if (caeLoadDemoBody(k)) { caeSyncGeometry(); st.workspace = 0; }
                    }
                }
                ImGui::EndMenu();
            }
            // v1.34.0 — недавние модели (список ведёт recent_files.h).
            {
                const std::vector<std::string> rec = recentfiles::load(recentfiles::defaultPath(), 6);
                if (ImGui::BeginMenu(_TR("Recent models", "Недавние модели"), !rec.empty())) {
                    for (size_t i = 0; i < rec.size(); ++i) {
                        const std::string shortName = recentfiles::shortName(rec[i]);
                        ImGui::PushID((int)i);
                        if (ImGui::MenuItem(shortName.c_str())) {
                            if (caeOpenModelPath(rec[i])) { caeSyncGeometry(); st.workspace = 0; }
                        }
                        if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", rec[i].c_str());
                        ImGui::PopID();
                    }
                    ImGui::Separator();
                    if (ImGui::MenuItem(_TR("Clear list", "Очистить список")))
                        recentfiles::clear(recentfiles::defaultPath());
                    ImGui::EndMenu();
                }
            }
            ImGui::Separator();
            if (ImGui::MenuItem(_TR("Main menu (start screen)…", "Главное меню (стартовый экран)…"), nullptr)) {
                aeroStartScreen = true;
                caeLog(0, "интерфейс", "открыт стартовый экран");
            }
            ImGui::Separator();
            if (ImGui::MenuItem(_TR("Save study…", "Сохранить исследование…"), nullptr)) caeSaveStudy();
            if (ImGui::MenuItem(_TR("Load study…", "Загрузить исследование…"), nullptr)) caeLoadStudy();
            ImGui::Separator();
            const bool haveRes = pr.results.valid;
            if (ImGui::MenuItem(_TR("Export results to CSV…", "Экспорт результатов в CSV…"), nullptr, false, haveRes))
                caeExportCSV();
            if (ImGui::MenuItem(_TR("Export report (TXT)…", "Экспорт отчёта (TXT)…"), nullptr)) caeExportReport();
            if (ImGui::MenuItem(_TR("Export engineering report (HTML)…", "Экспорт инженерного отчёта (HTML)…"), nullptr))
                caeExportHtmlReport();
            ImGui::Separator();
            if (ImGui::MenuItem(_TR("Exit", "Выход"), nullptr)) {
                caeLog(0, "интерфейс", "выход из программы по команде меню");
                aeroExitRequested = true;
            }
            ImGui::EndMenu();
        }
        // ---------- ВИД ----------
        if (ImGui::BeginMenu(_TR("View", "Вид"))) {
            for (int i = 0; i < UI_WORKSPACE_COUNT; ++i) {
                if (ImGui::MenuItem(uiWorkspaceName(i), (i == 0) ? "Ctrl+1" : (i == 1 ? "Ctrl+2" : "Ctrl+3"),
                                    st.workspace == i)) {
                    st.workspace = i;
                    caeLog(0, "интерфейс", "рабочее пространство: %s", uiWorkspaceName(i));
                }
            }
            ImGui::Separator();
            if (ImGui::MenuItem(_TR("Main menu", "Главное меню"), nullptr, st.menuBar)) st.menuBar = !st.menuBar;
            if (ImGui::MenuItem(_TR("Toolbar", "Панель инструментов"), nullptr, st.toolbar)) {
                st.toolbar = !st.toolbar;
                uiShowToolbar = st.toolbar;
            }
            if (ImGui::MenuItem(_TR("Project tree / Pipeline", "Дерево / Pipeline Browser"), nullptr, st.treePanel))
                st.treePanel = !st.treePanel;
            if (ImGui::MenuItem(_TR("Properties", "Свойства"), nullptr, st.propsPanel))
                st.propsPanel = !st.propsPanel;
            if (ImGui::MenuItem(_TR("Bottom tabs", "Нижние вкладки"), nullptr, st.bottomPanel))
                st.bottomPanel = !st.bottomPanel;
            if (ImGui::MenuItem(_TR("Hide all panels", "Скрыть все панели"), "F12", !st.panelsVisible)) {
                st.panelsVisible = !st.panelsVisible;
                caeLog(0, "интерфейс", "панели: %s", st.panelsVisible ? "показаны" : "скрыты");
            }
            if (ImGui::MenuItem(_TR("Maximize viewport", "Вид на всё окно"), "Ctrl+M", st.maximized)) {
                st.maximized = !st.maximized;
                caeLog(0, "интерфейс", "3D-вид: %s", st.maximized ? "на всё окно" : "в доке");
            }
            {
                CameraOrbitBenchmark& cb = cameraOrbitBench();
                const bool hasModel = !g_vertices.empty();
                if (!cb.active) ImGui::BeginDisabled(!hasModel);
                if (ImGui::MenuItem(_TR("Camera Orbit Benchmark", "Бенчмарк облёта камеры"),
                                    nullptr, cb.active)) {
                    if (cb.active) {
                        cb.stop(cameraPos, cameraFront, cameraUp, yaw, pitch, fov);
                        caeLog(0, "бенчмарк", "облёт камеры остановлен");
                    } else if (hasModel) {
                        cb.autoExitOnFinish = false;
                        cb.start(cameraPos, cameraFront, cameraUp, yaw, pitch, fov, center);
                        st.workspace = 0;
                        uiSelectedLeaf = 2;
                        caeLog(0, "бенчмарк", "запущен облёт камеры (%d об., %.0f град/с)",
                               cb.targetTurns, cb.speedDegPerSec);
                    }
                }
                if (!cb.active) ImGui::EndDisabled();
            }
            ImGui::Separator();
            if (ImGui::BeginMenu(_TR("Theme", "Тема оформления"))) {
                if (ImGui::MenuItem(_TR("SolidWorks Classic (Light)", "SolidWorks классическая (светлая)"),
                                    nullptr, st.theme == aeroui::ThemeSolidWorksLight)) {
                    st.theme = aeroui::ThemeSolidWorksLight;
                    uiTheme = st.theme;
                    aeroui::applyTheme(st.theme);
                    bgColor = aeroui::themePalette(st.theme).suggestedViewportBg;
                }
                if (ImGui::MenuItem(_TR("Engineering Graphite (Dark)", "Инженерный графит (тёмная)"),
                                    nullptr, st.theme == aeroui::ThemeGraphiteDark)) {
                    st.theme = aeroui::ThemeGraphiteDark;
                    uiTheme = st.theme;
                    aeroui::applyTheme(st.theme);
                    bgColor = aeroui::themePalette(st.theme).suggestedViewportBg;
                }
                ImGui::EndMenu();
            }
            if (ImGui::BeginMenu(_TR("Layout preset", "Компоновка панелей"))) {
                if (ImGui::MenuItem(_TR("SolidWorks (Manager left)",
                                        "SolidWorks (Менеджер слева)"),
                                    nullptr, st.layoutPreset == 0)) {
                    st.layoutPreset = 0;
                    uiLayoutPreset = 0;
                }
                if (ImGui::MenuItem(_TR("3-Column CAE (Tree left, Props right)",
                                        "3 колонки САПР (Дерево слева, Свойства справа)"),
                                    nullptr, st.layoutPreset == 1)) {
                    st.layoutPreset = 1;
                    uiLayoutPreset = 1;
                }
                ImGui::EndMenu();
            }
            if (ImGui::BeginMenu(_TR("Split View", "Разделение вида"))) {
                if (ImGui::MenuItem(_TR("Single 3D View", "Один 3D-вид"), nullptr, st.centerSplit == 0)) {
                    st.centerSplit = 0; uiCenterSplit = 0;
                }
                if (ImGui::MenuItem(_TR("3D | Convergence Plots", "3D | Графики сходимости"),
                                    nullptr, st.centerSplit == 1)) {
                    st.centerSplit = 1; uiCenterSplit = 1;
                }
                if (ImGui::MenuItem(_TR("3D | SpreadSheet View", "3D | Таблица SpreadSheet"),
                                    nullptr, st.centerSplit == 2)) {
                    st.centerSplit = 2; uiCenterSplit = 2;
                }
                ImGui::EndMenu();
            }
            ImGui::Separator();
            if (ImGui::BeginMenu(_TR("Font scale", "Масштаб шрифта"))) {
                for (float s : { 0.8f, 0.9f, 1.0f, 1.1f, 1.25f, 1.5f }) {
                    char b[32]; std::snprintf(b, sizeof(b), "%.2fx", s);
                    if (ImGui::MenuItem(b, nullptr, std::fabs(st.fontScale - s) < 0.01f)) {
                        st.fontScale = s;
                        uiScale = s;   // общий масштаб интерфейса движка
                        caeLog(0, "интерфейс", "масштаб шрифта панелей: %.2fx", s);
                    }
                }
                ImGui::EndMenu();
            }
            ImGui::EndMenu();
        }
        // ---------- ИССЛЕДОВАНИЕ ----------
        if (ImGui::BeginMenu(_TR("Study", "Исследование"))) {
            if (ImGui::BeginMenu(_TR("Analysis type", "Тип анализа"))) {
                if (ImGui::MenuItem(studyAnalysisName(StudyAnalysis::LinearStatic), nullptr,
                                    pr.analysis == StudyAnalysis::LinearStatic)) {
                    pr.analysis = StudyAnalysis::LinearStatic;
                    pr.results.clear(); pr.status = StudySolveStatus::NotStarted;
                    caeLog(0, "анализ", "выбран линейный статический расчёт");
                }
                if (ImGui::MenuItem(studyAnalysisName(StudyAnalysis::SteadyThermal), nullptr,
                                    pr.analysis == StudyAnalysis::SteadyThermal)) {
                    pr.analysis = StudyAnalysis::SteadyThermal;
                    pr.results.clear(); pr.status = StudySolveStatus::NotStarted;
                    caeLog(0, "анализ", "выбрана стационарная теплопередача");
                }
                if (ImGui::MenuItem(studyAnalysisName(StudyAnalysis::Modal), nullptr,
                                    pr.analysis == StudyAnalysis::Modal)) {
                    pr.analysis = StudyAnalysis::Modal;
                    pr.results.clear(); pr.status = StudySolveStatus::NotStarted;
                    caeLog(0, "анализ", "выбран модальный анализ");
                }
                ImGui::Separator();
                ImGui::TextDisabled("%s", _TR("transient — planned",
                                              "нестационарный — запланирован"));
                ImGui::EndMenu();
            }
            if (ImGui::MenuItem(_TR("Sync geometry from model", "Синхронизировать геометрию из модели"), nullptr))
                caeSyncGeometry();
            if (ImGui::MenuItem(_TR("Build volume mesh", "Построить объёмную сетку"), nullptr)) {
                st.workspace = 1; v.studySel = CAE_STUDY_MESH;
                caeBuildMesh();
            }
            if (ImGui::MenuItem(_TR("Solve", "Рассчитать"), "Ctrl+Enter", nullptr)) {
                st.workspace = 1;
                if (ImGui::GetIO().BackendPlatformUserData != nullptr)
                    caeSolveStartAsync(true);
                else
                    caeSolve(true);
            }
            if (ImGui::MenuItem(_TR("Clear results", "Очистить результаты"), nullptr, pr.results.valid)) {
                pr.results.clear();
                pr.status = StudySolveStatus::NotStarted;
                caeColorOverride = false;
                caeLog(0, "результаты", "результаты очищены");
            }
            ImGui::Separator();
            if (ImGui::BeginMenu(_TR("Unit system", "Система единиц"))) {
                if (ImGui::MenuItem(unitSystemName(StudyUnitSystem::SI), nullptr, pr.units == StudyUnitSystem::SI)) {
                    pr.units = StudyUnitSystem::SI;
                    caeLog(0, "единицы", "единицы интерфейса: СИ");
                }
                if (ImGui::MenuItem(unitSystemName(StudyUnitSystem::mmMPa), nullptr, pr.units == StudyUnitSystem::mmMPa)) {
                    pr.units = StudyUnitSystem::mmMPa;
                    caeLog(0, "единицы", "единицы интерфейса: мм–МПа–т–мВт");
                }
                ImGui::EndMenu();
            }
            ImGui::EndMenu();
        }
        // ---------- РЕЗУЛЬТАТЫ ----------
        if (ImGui::BeginMenu(_TR("Results", "Результаты"))) {
            const bool haveRes = pr.results.valid;
            if (ImGui::BeginMenu(_TR("Field", "Поле"), haveRes)) {
                size_t cnt = 0;
                const ResultFieldInfo* tab = resultFieldTable(&cnt);
                for (size_t i = 0; i < cnt; ++i) {
                    if (!resultFieldAvailable(pr.results, tab[i].id)) continue;
                    if (ImGui::MenuItem(tab[i].name, nullptr, v.field == tab[i].id)) {
                        v.field = tab[i].id;
                        st.workspace = 2;
                        caeApplyFieldToGeometry();
                        caeLog(0, "отображение", "поле: %s", tab[i].name);
                    }
                }
                ImGui::EndMenu();
            }
            if (ImGui::MenuItem(_TR("Color model by field", "Раскрасить модель по полю"), nullptr, v.colorGeometry, haveRes)) {
                v.colorGeometry = !v.colorGeometry;
                caeApplyFieldToGeometry();
            }
            if (ImGui::MenuItem(_TR("Auto scale range", "Автоматический диапазон"), nullptr, v.scale.autoRange, haveRes))
                v.scale.autoRange = !v.scale.autoRange;
            ImGui::Separator();
            if (ImGui::MenuItem(_TR("Point probe", "Проба в точке"), nullptr, v.probeEnabled, haveRes)) {
                v.probeEnabled = !v.probeEnabled; st.workspace = 2; v.resultSel = CAE_RES_PROBE;
            }
            if (ImGui::MenuItem(_TR("Slices", "Срезы"), nullptr, v.sliceEnabled, haveRes)) {
                st.workspace = 2; v.resultSel = CAE_RES_SLICE;
            }
            if (ImGui::MenuItem(_TR("Plots", "Графики"), nullptr, false, haveRes)) {
                st.workspace = 2; v.resultSel = CAE_RES_PLOT;
            }
            if (ImGui::MenuItem(_TR("Key values table", "Таблица величин"), nullptr, false, haveRes)) {
                st.workspace = 2; v.resultSel = CAE_RES_TABLE; st.bottomTab = 3;
            }
            if (ImGui::MenuItem(_TR("Mesh convergence study", "Исследование сходимости по сетке"), nullptr, false, haveRes)) {
                st.workspace = 2; v.resultSel = CAE_RES_CONV;
                caeRunMeshConvergence();
            }
            ImGui::Separator();
            if (ImGui::MenuItem(_TR("Export results to CSV…", "Экспорт результатов в CSV…"), nullptr, false, haveRes))
                caeExportCSV();
            if (ImGui::MenuItem(_TR("Export report (TXT)…", "Экспорт отчёта (TXT)…"), nullptr)) caeExportReport();
            ImGui::EndMenu();
        }
        // ---------- ОТЛАДКА (существующие функции движка) ----------
        if (ImGui::BeginMenu(_TR("Debug", "Отладка"))) {
            if (ImGui::MenuItem(_TR("Journal (F9)", "Журнал (F9)"), nullptr, debugLogEnabled())) {
                const bool on = !debugLogEnabled();
                debugLogSetEnabled(on);
                debugLogSetPhysics(on);
                debugLogSetOverlay(on);
            }
            if (ImGui::MenuItem(_TR("Debug report (F10)", "Отладочный отчёт (F10)"), nullptr)) {
                g_lastDebugReportPath = debugLogSaveReport();
                caeLog(0, "отладка", "отладочный отчёт сохранён: %s",
                       g_lastDebugReportPath.empty() ? "(ошибка записи)" : g_lastDebugReportPath.c_str());
            }
            if (ImGui::MenuItem(_TR("Recorder (F7)", "Самописец (F7)"), nullptr, tlEnabled)) {
                tlEnabled = !tlEnabled;
                if (tlEnabled) { tlPlaying = false; timelapseClear(); tlShowWindow = true; }
            }
            if (ImGui::MenuItem(_TR("Playback (F8)", "Просмотр (F8)"), nullptr, tlPlaying)) {
                if (timelapseFrameCount() > 0) { tlPlaying = !tlPlaying; tlShowWindow = true; }
                else caeLog(1, "самописец", "записи ещё нет — сначала нажмите F7");
            }
            ImGui::EndMenu();
        }
        // ---------- СПРАВКА ----------
        if (ImGui::BeginMenu(_TR("Help", "Справка"))) {
            if (ImGui::MenuItem(_TR("About Aeros Engine", "О программе Aeros Engine"), nullptr))
                ImGui::OpenPopup("AerosAbout");
            if (ImGui::MenuItem(_TR("Method and limitations", "Методика и ограничения"), nullptr))
                ImGui::OpenPopup("AerosLimits");
            if (ImGui::MenuItem(_TR("Keyboard shortcuts", "Горячие клавиши"), nullptr))
                ImGui::OpenPopup("AerosHotkeys");
            ImGui::Separator();
            if (ImGui::MenuItem(_TR("Check for updates (browser)", "Проверить обновления (браузер)"), nullptr)) {
                const bool ok = aerosOpenUrl(aerosReleasesUrl());
                caeLog(ok ? 0 : 2, "обновления",
                       ok ? "открыта страница релизов: установлена версия %s"
                          : "не удалось открыть браузер со страницей релизов",
                       AEROS_VERSION_STRING);
            }
            ImGui::EndMenu();
        }
        // ---------- СКРИПТЫ (LUA) ----------
        if (caeLuaMenuHook()) {
            if (ImGui::BeginMenu(_TR("Scripts (Lua)", "Скрипты (Lua)"))) {
                caeLuaMenuHook()();
                ImGui::EndMenu();
            }
        }
        ImGui::EndMenuBar();
    }

    // ---------- диалоги (всплывать могут только меню и диалоги) ----------
    if (ImGui::BeginPopupModal("AerosAbout", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        char b[256];
        ImGui::TextUnformatted("Aeros Engine");
        std::snprintf(b, sizeof(b), "%s %s", _TR("version", "версия"), AEROS_VERSION_STRING);
        ImGui::TextUnformatted(b);
        ImGui::TextWrapped("%s", _TR("AoS CAD/CAE environment: geometry editor, CFD (LBM), FEM structural and "
                                     "thermal analyses, results post-processing.",
                                     "Среда AoS CAD/CAE: редактор геометрии, CFD (LBM), прочностной и тепловой анализ "
                                     "МКЭ, постобработка результатов."));
        if (ImGui::Button(_TR("Close", "Закрыть"), ImVec2(-1, 0)) ||
            ImGui::IsKeyPressed(ImGuiKey_Escape, false)) ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
    }
    if (ImGui::BeginPopupModal("AerosLimits", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        ImGui::BeginChild("##limits", ImVec2(620, 320), true);
        ImGui::TextUnformatted(_TR("Implemented analyses", "Реализованные анализы"));
        ImGui::BulletText("%s", _TR("Linear static structural: isotropic linear elasticity (E, nu, rho), fixed / "
                                    "displacement / force / pressure / gravity conditions; displacements, stresses, "
                                    "von Mises, reactions, strain energy.",
                                    "Линейный статический прочностной: изотропная линейная упругость (E, ν, ρ), "
                                    "закрепления / перемещения / силы / давление / гравитация; перемещения, "
                                    "напряжения, фон Мизес, реакции, энергия деформации."));
        ImGui::BulletText("%s", _TR("Steady-state thermal: conduction (k), prescribed temperature, heat flux, "
                                    "volumetric generation, lumped convection; temperature field and heat flux.",
                                    "Стационарная теплопередача: теплопроводность (k), заданная температура, тепловой "
                                    "поток, объёмное тепловыделение, сосредоточенная конвекция; поле температур и "
                                    "тепловой поток."));
        ImGui::TextUnformatted(_TR("NOT implemented (do not appear as working modes)", "НЕ реализовано (не выдаётся за работающее)"));
        ImGui::BulletText("%s", _TR("Modal, transient, nonlinear, contact, anisotropy, shells/beams, "
                                    "automatic error estimation.",
                                    "Модальный, нестационарный, нелинейный, контактный анализ, анизотропия, "
                                    "оболочки/балки, автоматическая оценка погрешности."));
        ImGui::TextUnformatted(_TR("Method limitations", "Ограничения методики"));
        ImGui::BulletText("%s", _TR("Mesh: hexahedral Q1 over the model voxels; geometry is staircase-approximated "
                                    "with the cell size.",
                                    "Сетка: гексаэдры Q1 по вокселям модели; геометрия ступенчатая с шагом ячейки."));
        ImGui::BulletText("%s", _TR("Q1 elements lock in bending — refine the mesh for bending-dominated cases.",
                                    "Элементы Q1 завышают жёсткость при изгибе — измельчайте сетку."));
        ImGui::BulletText("%s", _TR("Solver: conjugate gradients with Jacobi preconditioning, matrix-free; "
                                    "iteration count grows with mesh size.",
                                    "Решатель: сопряжённые градиенты с диагональным предусловливанием, без хранения "
                                    "матрицы; число итераций растёт с размером сетки."));
        ImGui::BulletText("%s", _TR("The solve is synchronous: the interface freezes while it runs.",
                                    "Расчёт синхронный: интерфейс замирает на время решения."));
        ImGui::BulletText("%s", _TR("Accuracy is not claimed: the program shows the residual, the iteration count "
                                    "and warnings; mesh convergence is checked by the user.",
                                    "Точность не заявляется: программа показывает невязку, число итераций и "
                                    "предупреждения; сходимость по сетке проверяет пользователь."));
        ImGui::EndChild();
        if (ImGui::Button(_TR("Close", "Закрыть"), ImVec2(-1, 0)) ||
            ImGui::IsKeyPressed(ImGuiKey_Escape, false)) ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
    }
    // v1.34.0 — полный список горячих клавиш (единая таблица hotkeys.h).
    hotkeys::drawModal();
}

// -----------------------------------------------------
// Клавиатурные команды оболочки (вызывается из ui.cpp один раз за кадр).
// Esc намеренно НЕ используется: в движке он закрывает окно (input.cpp).
// -----------------------------------------------------
void caeHandleShortcuts(UiLayoutState& st) {
    ImGuiIO& io = ImGui::GetIO();
    const bool ctrl = io.KeyCtrl;
    if (ctrl && ImGui::IsKeyPressed(ImGuiKey_M, false)) {
        st.maximized = !st.maximized;
        caeLog(0, "интерфейс", "Ctrl+M: 3D-вид %s", st.maximized ? "на всё окно" : "в доке");
    }
    if (ctrl) {
        if (ImGui::IsKeyPressed(ImGuiKey_1, false)) st.workspace = 0;
        if (ImGui::IsKeyPressed(ImGuiKey_2, false)) st.workspace = 1;
        if (ImGui::IsKeyPressed(ImGuiKey_3, false)) st.workspace = 2;
    }
    // F12 намеренно не обрабатывается здесь: его перехватывает input.cpp на
    // уровне GLFW (там же, где и остальные клавиши движка). Он переключает
    // uiLayoutState().panelsVisible — то же самое состояние, что и меню.
    if (ctrl && ImGui::IsKeyPressed(ImGuiKey_Enter, false)) {
        caeSolve(true);
    }
    // Здесь НЕЛЬЗЯ принудительно возвращать panelsVisible = true при максимизации.
    // uiLayoutCompute() и так скрывает доки: showDocks = panelsVisible && !maximized.
    // Прежняя строка «максимизация не прячет доки навсегда» откатывала выбор
    // пользователя: в полноэкранном виде пункт «Скрыть все панели» (F12) и кнопка
    // «Панели (F12)» становились inert — нажатие тут же отменялось, а в настройки
    // записывалось «панели показаны» вопреки действию пользователя.
}

// -----------------------------------------------------
// Синхронизация нового состояния компоновки с прежними глобальными ключами
// (uiShowTree/uiTreeW/... из v1.28) — чтобы старые настройки не потерялись и
// чтобы остальные части движка видели согласованные значения.
// -----------------------------------------------------
void caeSyncLegacyLayout(const UiLayoutState& st) {
    uiDocked          = st.panelsVisible;
    uiShowTree        = st.panelsVisible && st.treePanel;
    uiShowProps       = st.panelsVisible && st.propsPanel;
    uiShowConsole     = st.panelsVisible && st.bottomPanel;
    uiTreeW           = (int)st.treeW;
    uiPropsW          = (int)st.propsW;
    uiBottomH         = (int)st.bottomH;
    uiTheme           = st.theme;
    uiLayoutPreset    = st.layoutPreset;
    uiShowToolbar     = st.toolbar;
    uiCenterSplit     = st.centerSplit;
    uiPipelineFrac    = st.pipelineFrac;
    uiCenterSplitFrac = st.centerSplitFrac;
    if (st.fontScale > 0.5f) uiScale = st.fontScale;
}

// Строка состояния оболочки (однострочная, для рабочих пространств Study / Results).
void caeDrawStatusBarCae(int workspace) {
    StudyProject& pr = studyProject();
    const StudyUnits u = pr.unitsSI();
    const aeroui::ThemePalette& pal = aeroui::themePalette(uiTheme);
    char b[384];
    std::snprintf(b, sizeof(b), "%s  |  %s  |  %s  |  %s",
                  uiWorkspaceName(workspace),
                  pr.name.c_str(),
                  studyAnalysisName(pr.analysis),
                  unitSystemName(pr.units));
    ImGui::TextUnformatted(b);
    ImGui::SameLine(0.0f, 10.0f);
    const ImVec4 stCol = (pr.results.status == StudySolveStatus::Converged) ? pal.okCol
                       : (pr.results.status == StudySolveStatus::NotConverged) ? pal.warnCol
                       : (pr.results.status == StudySolveStatus::Error) ? pal.errCol
                       : pal.textMuted;
    ImGui::TextColored(stCol, "%s", studyStatusName(pr.results.status));
    if (pr.results.valid) {
        if (pr.analysis == StudyAnalysis::LinearStatic)
            std::snprintf(b, sizeof(b), "|  |u|max %.4g %s  |  σ_vm %.4g %s  |  %.0f ms",
                          unitToDisplay(pr.results.maxDisplacement, u.length), unitNameLength(pr.units),
                          unitToDisplay(pr.results.maxVonMises, u.stress), unitNameStress(pr.units),
                          pr.results.solveTimeMs);
        else if (pr.analysis == StudyAnalysis::Modal)
            std::snprintf(b, sizeof(b), "|  %s %zu  |  f1 = %.4g Hz  |  %.0f ms",
                          _TR("modes", "мод"), pr.results.modalFrequenciesHz.size(),
                          pr.results.modalFrequenciesHz.empty() ? 0.0 : pr.results.modalFrequenciesHz[0],
                          pr.results.solveTimeMs);
        else
            std::snprintf(b, sizeof(b), "|  T %.4g..%.4g %s  |  q max %.4g %s  |  %.0f ms",
                          unitToDisplay(pr.results.minTemperature, u.temp),
                          unitToDisplay(pr.results.maxTemperature, u.temp), unitNameTemp(pr.units),
                          unitToDisplay(pr.results.maxHeatFlux, u.heatFlux), unitNameHeatFlux(pr.units),
                          pr.results.solveTimeMs);
        ImGui::SameLine(0.0f, 10.0f);
        ImGui::TextUnformatted(b);
    }
    const FemMesh& m = caeMesh();
    if (m.built) {
        std::snprintf(b, sizeof(b), "|  %s %dx%dx%d (%d)",
                      _TR("Mesh", "Сетка"), m.ex, m.ey, m.ez, m.elemCount);
        ImGui::SameLine(0.0f, 10.0f);
        ImGui::TextColored(pal.textMuted, "%s", b);
    }
}

