#include <imgui.h>

#include <iostream>
#include <string>
#include <cstdio>
#include <cmath>
#include <algorithm>
#include <chrono>
#include <sstream>
#include <fstream>
#include <vector>
#include <thread>

#include "globals.h"
#include "thermal_lbm.h"   // v1.37.0 — нужно до settings_table.inc
#include "settings_store.h"   // v1.32.0 — реестр настроек: профили, сброс, сохранение
#include "version.h"   // v1.31.2 — версия в строке состояния берётся из версии сборки
#include "debug_log.h"   // v1.25.0 — панель «Отладка и журнал»
#include "timelapse.h"   // v1.26.0 — панель «Режим вычислений: таймлапс физики»
#include "vulkan_renderer.h"
#include "stl_loader.h"
#include "model.h"
#include "streamlines.h"
#include "voxel_grid.h"
#include "mem_budget.h"     // v1.36.0 — оценка памяти и бюджета в интерфейсе
#include "atmosphere.h"
#include "test_mode.h"
#include "lbm.h"
#include "phys_sim.h"
#include "thermal_lbm.h"   // v1.37.0 — тепло и плавучесть
#include "forces.h"
#include "flow_field.h"  // v1.30.0 — aeroCpNonFinite, airSutherlandViscosity
#include "ui.h"
#include "lang.h"
// v1.31.0 — оболочка CAD/CAE: компоновка (ui_layout.h), закрепление панелей и
// меню (ui_dock.h), исследование и решатели МКЭ (study.h, fem_*.h, results_view.h)
// и редактор исследований (cae_ui.h). Модули разделены намеренно: оболочка окна,
// модель исследования, сетка, решатели и просмотр результатов — разные файлы.
#include "cae_ui.h"
#include "aero_ui_theme.h"
#include "aero_ui_widgets.h"
#include "aero_workbench.h"
#include "start_screen.h"   // v1.34.0 — главное меню (стартовый экран)
#include "recent_files.h"
#include "drop_files.h"   // v1.35.0 — разбор перетащенного файла   // v1.34.0 — недавние модели
#include "fsr.h"
#include "framegen.h"
#include "interesting.h"
#include "lite_config.h"
#include "camera_benchmark.h"
#include "aeros_ui/aeros_ui_lua.h"
#include "vtk_export.h"
#include "aero_polar.h"
#include "ui/ui_internal.h"

using namespace aeros_ui_int;

// =====================================================
// v1.26.0 — «Режим вычислений»: таймлапс физики.
//
// Пишется кольцевая история кадров (все скаляры физики, силы, времена подсистем,
// счётчик NaN/Inf, остаток сходимости LBM) и периодические снимки поля давления.
// Здесь — панель управления (в главном окне) и отдельное окно с графиками и
// тепловыми срезами, чтобы можно было «отмотать назад» и посмотреть, как именно
// развивался расчёт: где зародился срыв, когда поплыли числа, на каком кадре
// появились NaN и как в этот момент вели себя FPS и времена подсистем.
// =====================================================
namespace aeros_ui_int {
void saveRendererSetting(const char* value) {
    if (!value) return;
    std::vector<std::string> kept;
    {
        std::ifstream in("aeros_settings.ini");
        std::string line;
        while (std::getline(in, line)) {
            if (line.compare(0, 9, "renderer=") == 0) continue;
            if (line.compare(0, 4, "api=") == 0) continue;
            kept.push_back(line);
        }
    }
    std::ofstream out("aeros_settings.ini", std::ios::out | std::ios::trunc);
    if (!out) {
        DBG_ERROR("не удалось перезаписать aeros_settings.ini (renderer=%s) — файл недоступен для записи", value);
        return;
    }
    for (size_t i = 0; i < kept.size(); ++i) out << kept[i] << "\n";
    out << "renderer=" << value << "\n";
    bool ok = out.good();
    out.close();
    if (ok) {
        debugLogAction("выбор рендерера", "renderer=%s сохранён в aeros_settings.ini (старые записи удалены)", value);
        DBG_INFO("рендерер в настройках: %s (применится после перезапуска)", value);
    } else {
        DBG_ERROR("ошибка записи aeros_settings.ini (renderer=%s)", value);
    }
}

// =====================================================
} // namespace aeros_ui_int

// v1.28.0 — компоновка интерфейса как в инженерных CFD/САПР-пакетах
// (ANSYS Fluent, STAR-CCM+, ParaView): панели закреплены по краям экрана,
// 3D-вид остаётся в центре и ничем не перекрыт.
//
//   +-----------+---------------------------+---------------+
//   | Навигатор |                           |   Свойства    |
//   |  расчёта  |      3D-вид (viewport)    | выбранного    |
//   |  (дерево) |                           |    узла       |
//   +-----------+---------------------------+---------------+
//   | Консоль (журнал)  |  Мониторинг сходимости  | статус  |
//   +-----------------------------------------------+
//
// Разделы настроек не переписывались: каждый рисуется только когда выбран
// соответствующий узел дерева, поэтому ни одна настройка не потерялась и не
// сменила поведение. F12 скрывает/показывает панели — для скриншотов и видео.
// =====================================================
namespace {

struct UiLeaf { int group; int id; const char* ru; const char* en; };

static const char* const kUiGroupRu[] = {
    "Расчёт", "Модели и среда", "Сетка и решатель", "Результаты",
    "Мониторинг", "Вид", "Диагностика", "Настройки"
};
static const char* const kUiGroupEn[] = {
    "Setup", "Models & medium", "Mesh & solver", "Results",
    "Monitors", "View", "Diagnostics", "Settings"
};

static const UiLeaf kUiLeaves[] = {
    { 0,  1, "Общие и язык",                "General & language" },
    { 0,  8, "Рендерер",                    "Renderer" },
    { 0,  7, "Профиль качества (Lite)",     "Quality profile (Lite)" },
    { 0,  2, "Производительность",          "Performance" },
    { 1,  5, "Аэродинамика и визуализация", "Aerodynamics & vis" },
    { 1, 10, "Атмосфера (ISA)",             "Atmosphere (ISA)" },
    { 1,  9, "Поток и граничные условия",   "Flow & boundary conditions" },
    { 1,  3, "Апскейл (FSR)",               "Upscaling (FSR)" },
    { 1,  4, "Генерация кадров",            "Frame generation" },
    { 2, 14, "Воксельная сетка (коллизия)", "Voxel mesh (collision)" },
    { 2, 16, "Решатель LBM",                "LBM solver" },
    { 2, 21, "Такт физики (Гц)",            "Physics rate (Hz)" },
    { 3, 13, "Давление и силы",             "Pressure & forces" },
    { 3, 17, "Вычисления и экспорт",        "Compute & export" },
    { 3, 12, "Линии тока",                  "Streamlines" },
    { 3, 25, "Срез поля (|V|/p)",           "Field Slice (|V|/p)" },
    { 3,  6, "Эффекты потока и полёт",      "Flow effects & flight" },
    { 4, 19, "Самописец физики",            "Physics recorder" },
    { 4, 23, "Предсимуляция и поведение",   "Pre-Simulation & Behavior" },
    { 4, 18, "Диагностика и тесты",         "Diagnostics & tests" },
    { 5, 15, "Модель и отображение",        "Model & display" },
    { 6, 20, "Журнал и отладочный отчёт",   "Journal & debug report" },
    { 7, 22, "Профили и сброс настроек",    "Profiles & settings reset" },
    { 7, 26, "Пользовательское меню (Lua)", "User Menu (Lua)" },
};
static const int kUiLeafCount = (int)(sizeof(kUiLeaves) / sizeof(kUiLeaves[0]));

static const char* uiLeafName(int id) {
    for (int i = 0; i < kUiLeafCount; ++i)
        if (kUiLeaves[i].id == id)
            return (currentLanguage == Language::Russian) ? kUiLeaves[i].ru : kUiLeaves[i].en;
    return (currentLanguage == Language::Russian) ? "не выбран" : "none";
}

// Побайтовый поиск подстроки: ASCII сравниваем без учёта регистра, кириллица в
// UTF-8 — как есть (tolower по байтам UTF-8 работает неверно).
static bool uiContains(const char* hay, const char* needle) {
    if (!hay || !needle || !needle[0]) return true;
    size_t nl = strlen(needle);
    for (const char* p = hay; *p; ++p) {
        size_t i = 0;
        while (i < nl && p[i]) {
            char a = p[i], b = needle[i];
            if (a >= 'A' && a <= 'Z') a = (char)(a - 'A' + 'a');
            if (b >= 'A' && b <= 'Z') b = (char)(b - 'A' + 'a');
            if (a != b) break;
            ++i;
        }
        if (i == nl) return true;
    }
    return false;
}

static void drawUiTree() {
    UiLayoutState& stRef = uiLayoutState();
    if (aeroui::sectionHeader(_TR("Pipeline Browser", "Конвейер данных"), stRef.theme, true)) {
        aeroui::drawPipelineBrowser(stRef);
    }
    ImGui::Spacing();
    if (aeroui::sectionHeader(_TR("Modules & Settings", "Модули и настройки"), stRef.theme, true)) {
    static char filter[64] = {0};
    ImGui::SetNextItemWidth(-1.0f);
    ImGui::InputTextWithHint("##uiTreeFilter", _TR("Search nodes…", "Поиск по узлам…"),
                             filter, sizeof(filter));
    ImGui::Separator();

    int curGroup = -1;
    bool groupOpen = false;
    for (int i = 0; i < kUiLeafCount; ++i) {
        const UiLeaf& lf = kUiLeaves[i];
        const char* name = (currentLanguage == Language::Russian) ? lf.ru : lf.en;
        if (filter[0] && !uiContains(name, filter) && !uiContains(lf.en, filter)) continue;

        if (lf.group != curGroup) {
            if (curGroup >= 0 && groupOpen) ImGui::TreePop();
            curGroup = lf.group;
            const char* gname = (currentLanguage == Language::Russian)
                                    ? kUiGroupRu[curGroup] : kUiGroupEn[curGroup];
            groupOpen = ImGui::TreeNodeEx(gname, ImGuiTreeNodeFlags_DefaultOpen |
                                                 ImGuiTreeNodeFlags_SpanAvailWidth);
        }
        if (!groupOpen) continue;

        ImGui::PushID(lf.id);
        // В ImGui 1.92 флага SpanAvailWidth для Selectable больше нет: ширина
        // задаётся размером (-1 = занять всю доступную ширину).
        if (ImGui::Selectable(name, uiSelectedLeaf == lf.id, ImGuiSelectableFlags_None, ImVec2(0.0f, 0.0f))) {
            if (uiSelectedLeaf != lf.id) {
                uiSelectedLeaf = lf.id;
                debugLogAction("интерфейс", "выбран узел «%s»", name);
            }
        }
        ImGui::PopID();
    }
    if (curGroup >= 0 && groupOpen) ImGui::TreePop();

    ImGui::Separator();
    if (ImGui::TreeNodeEx(_TR("Layout", "Компоновка"), ImGuiTreeNodeFlags_SpanAvailWidth)) {
        // v1.31.0 — те же переключатели, что и в главном меню «Вид»: состояние
        // компоновки одно (ui_layout.h), поэтому значения не расходятся.
        UiLayoutState& stl = uiLayoutState();
        ImGui::Checkbox(_TR("Main menu (top)", "Главное меню (сверху)"), &stl.menuBar);
        ImGui::Checkbox(_TR("Navigator (left)", "Навигатор (слева)"), &stl.treePanel);
        ImGui::Checkbox(_TR("Properties (right)", "Свойства (справа)"), &stl.propsPanel);
        ImGui::Checkbox(_TR("Console & monitor (bottom)", "Консоль и мониторинг (внизу)"), &stl.bottomPanel);
        ImGui::Checkbox(_TR("Maximize viewport (Ctrl+M)", "Вид на всё окно (Ctrl+M)"), &stl.maximized);
        ImGui::SliderFloat(_TR("Navigator width, px", "Ширина навигатора, px"), &stl.treeW,
                           UiLayoutState::minTreeW(), UiLayoutState::maxTreeW(), "%.0f");
        ImGui::SliderFloat(_TR("Properties width, px", "Ширина свойств, px"), &stl.propsW,
                           UiLayoutState::minPropsW(), UiLayoutState::maxPropsW(), "%.0f");
        ImGui::SliderFloat(_TR("Bottom height, px", "Высота нижней полосы, px"), &stl.bottomH,
                           UiLayoutState::minBottomH(), UiLayoutState::maxBottomH(), "%.0f");
        ImGui::SliderFloat(_TR("UI scale", "Масштаб интерфейса"), &uiScale, 0.8f, 1.8f, "%.2fx");
        stl.fontScale = uiScale;
        ImGui::TextDisabled("%s", _TR("Panels are resized by dragging the dividers between them.",
                                      "Размеры панелей меняются перетаскиванием разделителей между ними."));
        ImGui::TextDisabled("%s", _TR("F12 — hide/show all panels (clean viewport).",
                                      "F12 — скрыть/показать все панели (чистый вид)."));
        ImGui::TextDisabled("%s", _TR("Layout and workspace are saved between runs.",
                                      "Компоновка и рабочее пространство сохраняются между запусками."));
        if (ImGui::Button(_TR("Reset layout", "Сбросить компоновку"))) {
            const int keepTheme = stl.theme;
            stl = UiLayoutState();
            stl.layoutPreset = 0;
            stl.toolbar = true;
            stl.theme = keepTheme;
            uiScale = 1.0f;
            debugLogAction("интерфейс", "компоновка сброшена к значениям по умолчанию");
        }
        ImGui::TreePop();
    }
    } // end Modules & Settings section
}

// Строка состояния (однострочная, умещается в statusH без обрезки; детали — во всплывающей подсказке).
static void drawUiStatusBar(int themeId) {
    const aeroui::ThemePalette& pal = aeroui::themePalette(themeId);
    const bool hasAnom = (lbmNegativePops > 0 || lbmBadPops > 0 || lbmRhoOutOfRange > 0 ||
                          lbmRhoNonFinite > 0 || lbmULimited > 0 || lbmPressureNonFinite > 0 ||
                          aeroCpNonFinite > 0);
    const ImVec4 solverCol = hasAnom ? pal.warnCol
                           : (lbmParams.enabled && lbmInitialized) ? pal.okCol
                           : pal.textMuted;
    ImGui::TextColored(solverCol, "%s",
                       (lbmParams.enabled && lbmInitialized)
                           ? _TR("LBM", "LBM")
                           : _TR("Potential", "Потенц."));
    ImGui::SameLine(0.0f, 10.0f);

    const float fps = deltaTime > 1e-6f ? 1.0f / deltaTime : 0.0f;
    if (lbmInitialized) {
        ImGui::Text("#%d  |  RMS %.2e  |  %s  |  %dx%dx%d  |  Vmax %.2f %s  |  Lift %.3f N  Drag %.3f N  |  %.0f FPS",
                    lbmCurrentStep, lbmResidualRho, useCUDA ? "CUDA" : "CPU",
                    lbmNx, lbmNy, lbmNz, lbmMaxVelocityWorld, _TR("m/s", "м/с"),
                    liftMagnitude, dragMagnitude, fps);
    } else {
        ImGui::Text("%s  |  %s: %d  |  Lift %.3f N  Drag %.3f N  |  %.0f FPS (%.1f %s)",
                    useCUDA ? "CUDA" : "CPU",
                    _TR("Tris", "Треуг."), modelVertexCount / 3,
                    liftMagnitude, dragMagnitude, fps, perfFrameMs, _TR("ms", "мс"));
    }
    if (physClock.fixed && physClock.saturated) {
        ImGui::SameLine(0.0f, 10.0f);
        ImGui::TextColored(pal.warnCol, "[%s]", _TR("Clock lag", "Отставание"));
    }
    if (hasAnom) {
        ImGui::SameLine(0.0f, 10.0f);
        ImGui::TextColored(pal.warnCol, "[%s]", _TR("Anomalies", "Аномалии"));
    }
    ImGui::SameLine(0.0f, 12.0f);
    ImGui::TextColored(pal.textMuted, "F12: %s", _TR("Panels", "Панели"));

    if (ImGui::IsWindowHovered(ImGuiHoveredFlags_AllowWhenBlockedByActiveItem)) {
        float q = 0.5f * airDensity * flowSpeed * flowSpeed;
        float cpLo = aeroCpAutoRange ? g_cpLo : aeroCpMin;
        float cpHi = aeroCpAutoRange ? g_cpHi : aeroCpMax;
        if (q > 1e-6f) { cpLo /= q; cpHi /= q; }
        ImGui::BeginTooltip();
        ImGui::Text("LBM: %dx%dx%d  |  rho %.5f  |  Cp [%.2f; %.2f]  |  Re %.0f  |  TKE %.2e",
                    lbmNx, lbmNy, lbmNz, lbmAvgRho, cpLo, cpHi, aeroReNumber, lbmTKE);
        ImGui::Text("%s: %.1f MB  |  %.1f FPS (%.2f ms)",
                    _TR("Memory", "Память"),
                    (float)(g_vertices.size() * 4 + g_distanceField.size() * 4) / (1024.0f * 1024.0f),
                    fps, perfFrameMs);
        if (physClock.fixed) {
            ImGui::Text("%s: %.0f Hz (%s %.1f Hz)  |  sim %.2f s",
                        _TR("Physics clock", "Такт физики"), physClock.hz,
                        _TR("actual", "факт"), physClock.achievedHz, physClock.simTime);
        }
        if (hasAnom) {
            ImGui::TextColored(pal.warnCol, "%s: neg %lld / bad %lld | rho %lld+%lld | |u| %lld | p %lld | Cp %lld",
                               _TR("Solver anomalies", "Аномалии решателя"),
                               lbmNegativePops, lbmBadPops, lbmRhoOutOfRange, lbmRhoNonFinite,
                               lbmULimited, lbmPressureNonFinite, aeroCpNonFinite);
        }
        ImGui::EndTooltip();
    }
}

} // namespace

// =====================================================
// Панель управления — v1.19.0 GoGonam AoS.
// =====================================================
void drawUI() {
if (aeroPolarState().running) {
    aeroPolarStepFrame();
}
// =====================================================
// v1.28.0 — панели закреплены по краям экрана, 3D-вид свободен в центре.
// v1.31.0 — оболочка профессиональной CAD/CAE-среды:
//   * сверху — ГЛАВНОЕ МЕНЮ и команды;
//   * слева  — дерево проекта/исследования;
//   * в центре — 3D-вид;
//   * справа — свойства ВЫБРАННОГО объекта или узла исследования;
//   * внизу  — вкладки: сообщения, сходимость, графики, результаты, журнал;
//   * у самого низа окна — ПОСТОЯННАЯ строка состояния.
// Размеры панелей меняются перетаскиванием разделителей, панели сворачиваются,
// 3D-вид временно разворачивается на всё окно (Ctrl+M), компоновка и текущее
// рабочее пространство сохраняются между запусками.
//
// Dear ImGui в репозитории — 1.92.9b БЕЗ ветки docking (IMGUI_HAS_DOCK не
// определён, ImGuiDockNode отсутствует) — проверено до выбора подхода. Поэтому
// закрепление панелей реализовано кодом приложения: прямоугольники считает
// ui_layout.h (проверено headless-тестом), окна по ним рисует ui_dock.h.
// Свободно плавающих окон в оболочке не осталось: всплывают только меню и диалоги.
// =====================================================
const float W = (float)(display_w > 320 ? display_w : 800);
const float H = (float)(display_h > 240 ? display_h : 600);
const ImGuiWindowFlags dockFlags =
    ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoCollapse |
    ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoBringToFrontOnFocus;
(void)dockFlags;   // флаги теперь внутри ui_dock.h (uiDockPanelFlags)

UiLayoutState& uiSt = uiLayoutState();

// v1.34.0 — интерфейс сообщает движку, что забирает клавиатуру: набор текста в
// поле ввода не должен одновременно двигать камеру (WASD) — раньше двигал.
aeroUiWantsKeyboard = ImGui::GetIO().WantTextInput;

// v1.35.0 — drag&drop: файл, перетащенный в окно, обрабатывается здесь, а не в
// колбэке GLFW. Расширение решает, чем грузить: .stl — модель (тот же путь, что
// «Открыть модель»), .aerosproj/.study/.aero — исследование. Неизвестный файл
// не игнорируется молча: причина пишется в журнал.
if (aeroDroppedFile[0]) {
    const std::string dropped(aeroDroppedFile);
    aeroDroppedFile[0] = '\0';
    const dropfiles::Kind kind = dropfiles::classify(dropped);
    if (kind == dropfiles::Kind::Model) {
        if (loadModel(dropped)) {
            aeroModelPath = dropped;
            recentfiles::add(dropped, recentfiles::defaultPath(), 6);
            caeSyncGeometry();
            aeroStartScreen = false;      // перетащили модель — экран больше не нужен
            debugLogAction("drag&drop", "модель загружена: %s", dropped.c_str());
        } else {
            debugLogAction("drag&drop", "не удалось загрузить модель: %s", dropped.c_str());
        }
    } else if (kind == dropfiles::Kind::Study) {
        if (caeLoadStudyPath(dropped)) {
            uiSt.workspace = 1;
            aeroStartScreen = false;
            debugLogAction("drag&drop", "исследование загружено: %s", dropped.c_str());
        } else {
            debugLogAction("drag&drop", "не удалось загрузить исследование: %s", dropped.c_str());
        }
    } else {
        debugLogAction("drag&drop",
                       "файл не открыт: %s (поддерживаются .stl и .aerosproj)", dropped.c_str());
    }
}

// Главное меню: Esc закрывает экран (а не программу), Ctrl+O открывает модель
// и из экрана, и из оболочки. Пока экран открыт, глобальные хоткеи оболочки
// (Ctrl+1/2/3, Ctrl+Enter) не обрабатываются: они относятся к сцене под ним.
if (aeroStartScreen) {
    if (ImGui::IsKeyPressed(ImGuiKey_Escape, false)) {
        // v1.35.1 — без модели за экраном пусто: Esc не закрывает меню, иначе
        // пользователь попадал в пустую оболочку сразу после запуска.
        if (startscreen::canClose()) {
            aeroStartScreen = false;
            debugLogAction("главное меню", "закрыто клавишей Esc");
        } else {
            debugLogAction("главное меню", "Esc: модели ещё нет — выберите модель или «Продолжить без модели»");
        }
    }
    if (ImGui::GetIO().KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_O, false)) {
        if (startscreen::perform(startscreen::Action::OpenModel, uiSt)) aeroStartScreen = false;
    }
} else {
    ensureLuaUiInitialized();
    {
        bool ok = false;
        if (luaUiEngine().pollAutoReload(ImGui::GetTime(), &ok)) {
            debugLogAction("LuaUI", ok ? "auto-reloaded %s" : "auto-reload error: %s",
                           ok ? luaUiEngine().scriptPath().c_str()
                              : luaUiEngine().lastError().c_str());
        }
    }
    caeHandleShortcuts(uiSt);                   // Ctrl+M, Ctrl+1/2/3, Ctrl+Enter
    if (ImGui::GetIO().KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_F9, false)) {
        reloadLuaUiScript();
    }
    if (ImGui::GetIO().KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_O, false)) {
        if (startscreen::perform(startscreen::Action::OpenModel, uiSt)) aeroStartScreen = false;
    }
    if (!ImGui::GetIO().WantTextInput) {
        if (ImGui::IsKeyPressed(ImGuiKey_Keypad1, false)) aeroui::applyCameraPreset(4); // Front (+Z)
        if (ImGui::IsKeyPressed(ImGuiKey_Keypad3, false)) aeroui::applyCameraPreset(0); // Side (+X)
        if (ImGui::IsKeyPressed(ImGuiKey_Keypad7, false)) aeroui::applyCameraPreset(2); // Top (+Y)
        if (ImGui::IsKeyPressed(ImGuiKey_Keypad0, false)) aeroui::applyCameraPreset(5); // Iso
    }
    if (ImGui::GetIO().KeyCtrl && ImGui::GetIO().KeyShift && ImGui::IsKeyPressed(ImGuiKey_S, false)) {
        aeroCleanScreenshotRequested = true;
    }
}
// v1.35.0 — автосохранение исследования (раз в 5 минут, только если есть
// геометрия). Выключено галочкой в настройках.
caeAutosaveTick(aeroAutosaveStudies);

// ---------- v1.35.1) ГЛАВНОЕ МЕНЮ ЗАКРЫВАЕТ ОБОЛОЧКУ ----------
//
// Пока открыт стартовый экран, вся оболочка (главное меню окна, дерево проекта,
// свойства, нижние вкладки, строка состояния, разделители) НЕ рисуется: экран
// занимает окно целиком и является единственным интерфейсом.
//
// Зачем. Раньше панели строились и под экраном: они просвечивали по краям и в
// местах, где экран их не перекрывал, — пользователь видел одновременно «два
// интерфейса» (дерево слева, «Поток» справа, вкладки снизу) ещё ДО выбора
// модели. Теперь боковые и нижние панели появляются только после того, как в
// главном меню выбрана модель, демо-тело или исследование (либо нажато
// «Продолжить без модели»). Состояние оболочки при этом не теряется: компоновка
// и рабочее пространство живут в uiLayoutState() и рисуются со следующего кадра.
static int s_appliedTheme = -1;
if (s_appliedTheme != uiSt.theme) {
    aeroui::applyTheme(uiSt.theme);
    s_appliedTheme = uiSt.theme;
}

if (aeroStartScreen) {
    startscreen::draw(uiSt);
    return;
}

const UiLayoutRects L = uiLayoutCompute(uiSt, W, H);
const float uiFontScale = glm::clamp(uiSt.fontScale, 0.7f, 2.0f);
caeSyncLegacyLayout(uiSt);                      // прежние ui* флаги — зеркала

// ---------- 0) ГЛАВНОЕ МЕНЮ И ПАНЕЛЬ ИНСТРУМЕНТОВ — верхний край ----------
if (L.menuVisible && L.menu.valid()) {
    if (uiDockBeginMenuBar(L.menu, uiFontScale)) {
        caeDrawMainMenu(uiSt);
        uiDockEndMenuBar();
    }
}
if (L.toolbarVisible && L.toolbar.valid()) {
    if (uiDockBeginToolbar(L.toolbar, uiFontScale, uiSt.theme)) {
        aeroui::drawParaViewToolbar(uiSt);
        uiDockEndToolbar();
    }
}

// ---------- 1) ДЕРЕВО ПРОЕКТА / PIPELINE BROWSER — левый край ----------
if (L.tree.valid()) {
    char treeTitle[192];
    if (uiSt.layoutPreset == 0 && uiSt.workspace == 0)
        std::snprintf(treeTitle, sizeof(treeTitle), "%s", _TR("FeatureManager", "Дерево построения"));
    else
        std::snprintf(treeTitle, sizeof(treeTitle), "%s — %s",
                      _TR("Project", "Проект"), uiWorkspaceName(uiSt.workspace));
    const bool treeOpen = uiDockBeginPanel(treeTitle, L.tree, uiFontScale);
    if (treeOpen) {
        if (uiDockWorkspaceTabs(uiSt))
            debugLogAction("интерфейс", "рабочее пространство: %s", uiWorkspaceName(uiSt.workspace));
        ImGui::Separator();
        ImGui::BeginChild("##treeBody", ImVec2(-1, -1), false);
        if (uiSt.workspace == 1)      caeDrawStudyTree();
        else if (uiSt.workspace == 2) caeDrawResultsTree();
        else                          drawUiTree();
        ImGui::EndChild();
    }
    uiDockEndPanel();
}

// ---------- 2) СВОЙСТВА ВЫБРАННОГО ОБЪЕКТА (Properties) ----------
if (L.props.valid()) {
    char propsTitle[192];
    std::snprintf(propsTitle, sizeof(propsTitle), "%s — %s",
                  _TR("Properties", "Свойства"),
                  (uiSt.workspace == 1) ? caeStudySelName(caeView().studySel)
                  : (uiSt.workspace == 2) ? caeResultSelName(caeView().resultSel)
                  : uiLeafName(uiSelectedLeaf));
    const bool propsOpen = uiDockBeginPanel(propsTitle, L.props, uiFontScale);
    if (propsOpen) {
        aeroui::drawPropertiesActionBar(uiSt.workspace, uiSt.theme);
    }
    if (propsOpen && uiSt.workspace == 1) {
        caeDrawStudyProps();
    } else if (propsOpen && uiSt.workspace == 2) {
        caeDrawResultsProps();
    } else if (propsOpen) {
    // ===== рабочее пространство «Модель»: свойства выбранного узла =====
    ImGui::SetWindowFontScale(uiFontScale);
    const aeroui::ThemePalette& pal = aeroui::themePalette(uiSt.theme);

    if (!g_vertices.empty()) {
        const glm::vec3 modelSize = maxBB - minBB;
        ImGui::TextColored(pal.textMuted, "%d %s | %dx%dx%d | %.2f×%.2f×%.2f m | Re %.0f",
                           modelVertexCount / 3, _TR("tris", "треуг."),
                           g_voxNx, g_voxNy, g_voxNz,
                           modelSize.x, modelSize.y, modelSize.z, aeroReNumber);
        const VoxelPlan plan = voxelPlan(modelSize, voxelResolution, membudget::budgetBytes());
        if (!plan.fits) {
            ImGui::TextColored(pal.errCol, "%s",
                               _TR("Grid exceeds memory budget — lower resolution in Voxel Mesh",
                                   "Сетка превышает бюджет памяти — снизьте разрешение в «Воксельная сетка»"));
        }
        if (!g_voxelThinWarning.empty()) {
            ImGui::PushStyleColor(ImGuiCol_Text, pal.warnCol);
            ImGui::TextWrapped("%s", g_voxelThinWarning.c_str());
            ImGui::PopStyleColor();
            if (ImGui::SmallButton(_TR("Increase resolution", "Увеличить разрешение"))) {
                const int next = std::min(512, std::max(8, g_voxelUsedRes * 2));
                voxelResolution = next;
                if (reloadActiveModel()) caeSyncGeometry();
            }
        }
        if (!g_voxelBuildError.empty()) {
            ImGui::PushStyleColor(ImGuiCol_Text, pal.errCol);
            ImGui::TextWrapped("%s", g_voxelBuildError.c_str());
            ImGui::PopStyleColor();
        }
    } else {
        ImGui::TextColored(pal.textMuted, "%s", _TR("No geometry loaded — File → Open STL",
                                                     "Нет геометрии — Файл → Открыть модель"));
    }
    ImGui::Separator();


// Language selector — always on top
    ImGui::PushItemWidth(std::max(100.0f, ImGui::GetContentRegionAvail().x * 0.52f));
    drawModelSetupPanels(pal);
    drawModelVizPanels(pal, uiFontScale);
    drawModelSolverPanels(pal);
    ImGui::PopItemWidth();
    }
    // ===== конец панели «Модель» =====
    uiDockEndPanel();
}   // v1.31.0 — конец панели свойств

// ---------- 3) НИЖНИЕ ВКЛАДКИ: сообщения / сходимость / графики / результаты / журнал ----------
// В инженерных пакетах это отдельная пристыкованная полоса с вкладками: лог
// решателя, кривые сходимости, графики результатов, таблица величин и журнал.
// Всё, что было в v1.28 (консоль и мониторинг самописца), сохранено — просто
// разложено по вкладкам, чтобы не мешать друг другу.
if (L.bottom.valid()) {
    const bool bottomOpen = uiDockBeginPanel(
        _TR("Console & convergence monitor", "Консоль и мониторинг сходимости"),
        L.bottom, uiFontScale);
    if (bottomOpen) {
        if (ImGui::BeginTabBar("##bottomTabs", ImGuiTabBarFlags_None)) {
            for (int t = 0; t < UI_BOTTOM_TAB_COUNT; ++t) {
                char tabId[96];
                std::snprintf(tabId, sizeof(tabId), "%s##bt%d", uiBottomTabName(t), t);
                const bool wantSel = (uiSt.bottomTab == t);
                if (!ImGui::BeginTabItem(tabId, nullptr,
                                         wantSel ? ImGuiTabItemFlags_SetSelected : ImGuiTabItemFlags_None))
                    continue;
                uiSt.bottomTab = t;
                ImGui::BeginChild("##tabBody", ImVec2(-1, -1), false);
                const ImVec2 avail = ImGui::GetContentRegionAvail();

                if (t == 0) {
                    // --- СООБЩЕНИЯ: слева общий журнал движка, справа — исследование ---
                    float consoleW = avail.x * 0.5f;
                    if (consoleW < 200.0f) consoleW = avail.x;
                    ImGui::BeginChild("##uiConsole", ImVec2(consoleW, avail.y), false);
                    ImGui::TextDisabled("%s", _TR("Console — journal of events and actions (F9 to record)",
                                                  "Консоль — журнал событий и действий (F9 — запись)"));
                    int nRec = debugLogRecentCount();
                    int maxLines = (int)((avail.y - 24.0f) / 16.0f);
                    if (maxLines > nRec) maxLines = nRec;
                    if (maxLines > 80) maxLines = 80;
                    const aeroui::ThemePalette& palB = aeroui::themePalette(uiSt.theme);
                    for (int k = maxLines - 1; k >= 0; --k) {
                        std::string line = debugLogRecent(k);
                        ImVec4 col = palB.textPrimary;
                        if (line.find("[ERROR]") != std::string::npos)      col = palB.errCol;
                        else if (line.find("[WARN ") != std::string::npos)  col = palB.warnCol;
                        else if (line.find("[ACTION]") != std::string::npos)col = palB.accent;
                        else if (line.find("[PHYS") != std::string::npos)   col = palB.okCol;
                        ImGui::TextColored(col, "%s", line.c_str());
                    }
                    if (nRec == 0)
                        ImGui::TextDisabled("%s", _TR("Journal is empty — press F9 to start recording",
                                                      "Журнал пуст — нажмите F9, чтобы начать запись"));
                    ImGui::EndChild();
                    if (consoleW < avail.x) {
                        ImGui::SameLine();
                        ImGui::BeginChild("##caeConsole", ImVec2(0, avail.y), false);
                        caeDrawBottomMessages();
                        ImGui::EndChild();
                    }
                }
                else if (t == 1) {
                    // --- СХОДИМОСТЬ: кривые самописца слева, решатель МКЭ справа ---
                    float monW = avail.x * 0.45f;
                    if (monW < 200.0f) monW = avail.x;
                    ImGui::BeginChild("##uiMonitor", ImVec2(monW, avail.y), false);
                    ImGui::TextDisabled("%s", _TR("Convergence monitor — recorder history (F7 record, F8 play, F11 fullscreen)",
                                                  "Мониторинг сходимости — история самописца (F7 запись, F8 просмотр, F11 на всё окно)"));
                    float ch = (avail.y - 40.0f) / 3.0f;
                    if (ch < 16.0f) ch = 16.0f;
                    if (ch > 96.0f) ch = 96.0f;
                    const aeroui::ThemePalette& palMon = aeroui::themePalette(uiSt.theme);
                    drawTLChart(_TR("residual RMS drho", "остаток RMS drho"), tlValResidual, aeroui::toU32(palMon.accent), ch);
                    drawTLChart(_TR("lift Y, N", "подъёмная Y, Н"), tlValLiftY, aeroui::toU32(palMon.okCol), ch);
                    drawTLChart(_TR("LBM anomalies", "аномалии LBM"), tlValLbmAnomaly, aeroui::toU32(palMon.warnCol), ch);
                    ImGui::EndChild();
                    if (monW < avail.x) {
                        ImGui::SameLine();
                        ImGui::BeginChild("##caeConv", ImVec2(0, avail.y), false);
                        caeDrawBottomConvergence();
                        ImGui::EndChild();
                    }
                }
                else if (t == 2) caeDrawBottomPlots();
                else if (t == 3) caeDrawBottomResults();
                else if (t == 4) {
                    // --- ЖУРНАЛ: состояние файла журнала и последние записи ---
                    ImGui::TextWrapped("%s: %s", _TR("Journal file", "Файл журнала"),
                                       debugLogFilePath().empty() ? "(не открыт)" : debugLogFilePath().c_str());
                    if (debugLogPhysicsEnabled())
                        ImGui::TextWrapped("%s: %s", _TR("Physics journal", "Журнал физики"),
                                           debugLogPhysicsFilePath().c_str());
                    ImGui::Text("%s: %lld | %s: %d | %s: %s", _TR("Records", "Записей"), debugLogTotalCount(),
                                _TR("Errors", "Ошибок"), debugLogErrorCount(),
                                _TR("last report", "последний отчёт"),
                                g_lastDebugReportPath.empty() ? "(не сохранялся)" : g_lastDebugReportPath.c_str());
                    ImGui::Separator();
                    int shown = debugLogRecentCount();
                    if (shown > 40) shown = 40;
                    const aeroui::ThemePalette& palJ = aeroui::themePalette(uiSt.theme);
                    for (int i = shown - 1; i >= 0; --i) {
                        std::string line = debugLogRecent(i);
                        ImVec4 col = palJ.textPrimary;
                        if (line.find("[ERROR]") != std::string::npos) col = palJ.errCol;
                        else if (line.find("[WARN ") != std::string::npos) col = palJ.warnCol;
                        else if (line.find("[ACTION]") != std::string::npos) col = palJ.accent;
                        ImGui::TextColored(col, "%s", line.c_str());
                    }
                    if (shown == 0) ImGui::TextDisabled("%s", _TR("Journal is empty", "Журнал пуст"));
                }

                ImGui::EndChild();
                ImGui::EndTabItem();
            }
            ImGui::EndTabBar();
        }
    }
    uiDockEndPanel();
}

// ---------- 4) СТРОКА СОСТОЯНИЯ — постоянная полоса у самого низа окна ----------
// Не сворачивается и не отключается: по требованию к оболочке САПР состояние
// расчёта видно всегда, даже когда 3D-вид развёрнут на всё окно.
if (L.status.valid()) {
    if (uiDockBeginStatusBar(L.status, uiFontScale, uiSt.theme)) {
        if (uiSt.workspace == 0) drawUiStatusBar(uiSt.theme);
        else caeDrawStatusBarCae(uiSt.workspace);
        uiDockEndStatusBar();
    }
}

// ---------- 4.5) ВТОРИЧНЫЙ ВИД В ЦЕНТРЕ (Split View: Сходимость / SpreadSheet) ----------
if (L.secondaryVisible && L.viewportSecondary.valid()) {
    const char* secTitle = (uiSt.centerSplit == 2)
                           ? _TR("SpreadSheet View", "Таблица SpreadSheet")
                           : _TR("Convergence Monitor", "Графики сходимости");
    if (uiDockBeginSecondaryView(secTitle, L.viewportSecondary, uiFontScale)) {
        aeroui::drawSecondaryCenterView(uiSt);
    }
    uiDockEndSecondaryView();
}

// ---------- 5) РАЗДЕЛИТЕЛИ ПАНЕЛЕЙ — тянутся мышью, размеры сохраняются ----------
uiDockDrawSplitters(uiSt, L);

// ---------- v1.36.0) СЕТКА НЕ ВЛЕЗЛА В ПАМЯТЬ — СПРАШИВАЕМ ----------
//
// Раньше в этой ситуации voxel_grid.cpp молча уменьшал сетку и продолжал
// расчёт: пользователь не знал, что числа получены на другой сетке. Теперь
// показывается выбор с фактическими числами: сколько нужно, сколько есть и до
// какого разрешения уменьшить.
if (g_voxelDialogPending) {
    ImGui::OpenPopup(_TR("Voxel grid does not fit in memory", "Сетка не помещается в память"));
    if (ImGui::BeginPopupModal(_TR("Voxel grid does not fit in memory",
                                   "Сетка не помещается в память"),
                               nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        ImGui::PushTextWrapPos(560.0f * uiFontScale);
        ImGui::TextWrapped("%s", g_voxelBuildError.c_str());
        ImGui::Spacing();
        ImGui::TextDisabled("%s", _TR("The model is loaded and visible, but the solver is not running.",
                                      "Модель загружена и видна, но решатель не запущен."));
        ImGui::PopTextWrapPos();
        ImGui::Spacing();
        ImGui::Separator();
        if (g_voxelSuggestedRes > 0) {
            char label[192];
            std::snprintf(label, sizeof(label),
                          _TR("Reduce to %d and compute", "Уменьшить до %d и посчитать"),
                          g_voxelSuggestedRes);
            if (ImGui::Button(label)) {
                voxelResolution = g_voxelSuggestedRes;
                g_voxelDialogPending = false;
                g_voxelBuildError.clear();
                debugLogAction("вокселизация", "разрешение уменьшено до %d по выбору пользователя",
                               voxelResolution);
                if (reloadActiveModel()) {
                    caeSyncGeometry();
                } else {
                    debugLogAction("вокселизация", "повторная загрузка %s не удалась",
                                   aeroModelPath.c_str());
                }
                ImGui::CloseCurrentPopup();
            }
            ImGui::SameLine();
        }
        if (ImGui::Button(_TR("Leave without computation", "Оставить без расчёта"))) {
            g_voxelDialogPending = false;
            debugLogAction("вокселизация", "пользователь отказался уменьшать сетку");
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
    }
}

// Оверлеи 3D-вьюпорта (XYZ-ориентатор + инженерный Colorbar в стиле ParaView)
aeroui::drawViewportOverlays(L.viewport, uiSt.theme);

    // Экранный оверлей журнала (включается галочкой или F9) — виден, даже когда
    // панель свёрнута: удобно снимать видео проблемы.
    if (debugLogOverlayEnabled() && !(uiDocked && uiShowConsole)) {
        ImGui::SetNextWindowSize(ImVec2(760, 220), ImGuiCond_FirstUseEver);
        ImGui::SetNextWindowPos(ImVec2(12, (float)(display_h > 260 ? display_h - 260 : 12)), ImGuiCond_FirstUseEver);
        if (ImGui::Begin(_TR("Journal (F9)", "Журнал (F9)"), nullptr, ImGuiWindowFlags_NoCollapse)) {
            const aeroui::ThemePalette& palOvl = aeroui::themePalette(uiSt.theme);
            int n = debugLogRecentCount();
            if (n > 14) n = 14;
            for (int i = n - 1; i >= 0; --i) {
                std::string line = debugLogRecent(i);
                ImVec4 col = palOvl.textPrimary;
                if (line.find("[ERROR]") != std::string::npos) col = palOvl.errCol;
                else if (line.find("[WARN ") != std::string::npos) col = palOvl.warnCol;
                else if (line.find("[ACTION]") != std::string::npos) col = palOvl.accent;
                ImGui::TextColored(col, "%s", line.c_str());
            }
            if (n == 0) ImGui::Text("%s", _TR("Journal is empty", "Журнал пуст"));
        }
        ImGui::End();
    }

    // v1.26.0 — окно таймлапса физики (графики истории и снимки поля давления)
    drawTimelapseWindow();

    // v1.35.1 — главное меню здесь больше не рисуется: при открытом экране
    // drawUI() выходит раньше и оболочку не строит вовсе (см. начало функции).
}
