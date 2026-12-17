#ifndef AEROS_WORKBENCH_H
#define AEROS_WORKBENCH_H
// =====================================================
// AeroUI Workbench — рабочая среда в стиле SolidWorks:
//   * CommandManager (лента инструментов с вкладками Модель / Исследование / Поток / Вид)
//   * Heads-up View Toolbar (центрированная панель вида внутри 3D-окна)
//   * FeatureManager (дерево элементов с иконками видимости и статусами)
//   * PropertyManager (шапка OK / Сбросить + сворачиваемые группы параметров)
//   * Вторичный сплит-вид (Сходимость / Таблица)
//   * Оверлеи 3D-вида: триада осей XYZ и инженерный Colorbar
// =====================================================

#include <imgui.h>
#include <glm/glm.hpp>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

#include "globals.h"
#include "lbm.h"
#include "forces.h"
#include "streamlines.h"
#include "model.h"
#include "stl_loader.h"
#include "recent_files.h"
#include "timelapse.h"
#include "debug_log.h"
#include "flow_field.h"
#include "ui_layout.h"
#include "ui_dock.h"
#include "aero_ui_theme.h"
#include "aero_ui_widgets.h"
#include "cae_ui.h"

namespace aeroui {

// Применить тему и подстроить цвет фона 3D-сцены.
inline void setThemeAndApply(UiLayoutState& st, int newTheme, bool syncViewportBg = true) {
    newTheme = (newTheme == ThemeSolidWorksLight) ? ThemeSolidWorksLight : ThemeGraphiteDark;
    uiTheme = newTheme;
    st.theme = newTheme;
    applyTheme(newTheme);
    if (syncViewportBg) {
        bgColor = themePalette(newTheme).suggestedViewportBg;
    }
}

// Быстрые пресеты камеры: 0=+X, 1=-X, 2=+Y, 3=-Y, 4=+Z, 5=Iso, 6=Fit
inline void applyCameraPreset(int preset) {
    const float dim = (maxDim > 1e-4f) ? maxDim : 1.0f;
    const float dist = dim * 2.2f;
    if (preset == 0)      { yaw = 180.0f; pitch = 0.0f; }    // +X
    else if (preset == 1) { yaw = 0.0f;   pitch = 0.0f; }    // -X
    else if (preset == 2) { yaw = -90.0f; pitch = -89.0f; }  // +Y (сверху)
    else if (preset == 3) { yaw = -90.0f; pitch = 89.0f; }   // -Y (снизу)
    else if (preset == 4) { yaw = -90.0f; pitch = 0.0f; }    // +Z
    else if (preset == 5) { yaw = -135.0f; pitch = -24.0f; } // Iso

    const float yr = glm::radians(yaw);
    const float pr = glm::radians(pitch);
    glm::vec3 front(std::cos(yr) * std::cos(pr), std::sin(pr), std::sin(yr) * std::cos(pr));
    const float fl = glm::length(front);
    front = (fl > 1e-6f) ? (front / fl) : glm::vec3(0.0f, 0.0f, -1.0f);
    cameraFront = front;
    cameraUp = glm::vec3(0.0f, 1.0f, 0.0f);
    cameraPos = center - front * dist;
}

// Закладки камеры (4 слота, сохраняются в aeros_settings.ini)
using CameraBookmark = AerosCameraBookmark;
inline CameraBookmark (&g_cameraBookmarks)[4] = g_aeroCameraBookmarks;

inline void saveCameraBookmark(int slot) {
    if (slot < 0 || slot >= 4) return;
    CameraBookmark& b = g_cameraBookmarks[slot];
    b.valid = true;
    b.pos = cameraPos;
    b.front = cameraFront;
    b.yawDeg = yaw;
    b.pitchDeg = pitch;
    b.fovDeg = fov;
}

inline bool loadCameraBookmark(int slot) {
    if (slot < 0 || slot >= 4) return false;
    const CameraBookmark& b = g_cameraBookmarks[slot];
    if (!b.valid) return false;
    cameraPos = b.pos;
    cameraFront = b.front;
    yaw = b.yawDeg;
    pitch = b.pitchDeg;
    fov = b.fovDeg;
    return true;
}

// Индекс активной вкладки CommandManager SolidWorks.
inline int& commandManagerTab() {
    static int tab = 0; // 0=Модель, 1=Исследование, 2=Поток (LBM), 3=Вид
    return tab;
}

// Главная лента CommandManager в стиле SolidWorks под строкой меню.
inline void drawParaViewToolbar(UiLayoutState& st) {
    const ThemePalette& p = themePalette(st.theme);
    const float winH = ImGui::GetWindowHeight();
    const bool tallCommandManager = (winH >= 48.0f);

    auto drawSep = [&](float hSep) {
        ImGui::SameLine(0.0f, 4.0f);
        const ImVec2 sp = ImGui::GetCursorScreenPos();
        ImGui::GetWindowDrawList()->AddLine(ImVec2(sp.x, sp.y + 2.0f),
                                            ImVec2(sp.x, sp.y + hSep - 2.0f),
                                            toU32(p.borderStrong), 1.0f);
        ImGui::Dummy(ImVec2(4.0f, hSep));
        ImGui::SameLine(0.0f, 4.0f);
    };

    auto openFileAction = [&]() {
        std::string path = openFileDialog();
        if (!path.empty() && loadModel(path)) {
            aeroModelPath = path;
            recentfiles::add(path, recentfiles::defaultPath(), 6);
            caeSyncGeometry();
            applyCameraPreset(6);
        }
    };

    auto toggleLbmAction = [&]() {
        lbmParams.enabled = !lbmParams.enabled;
        if (lbmParams.enabled) {
            if (!lbmInitialized && !g_vertices.empty()) {
                lbmActivateWithPrecompute(8);
            } else if (lbmInitialized && lbmCurrentStep < 4) {
                stepLBMCPUEx(6, true);
                computeLBMVorticityAndQ();
            }
            if (showStreamlines) computeStreamlines();
            updateVertexColors();
        }
        debugLogAction("тулбар", "LBM %s", lbmParams.enabled ? "включён" : "на паузе");
    };

    if (tallCommandManager) {
        // --- Верхняя строка: вкладки CommandManager SolidWorks + компоновка и тема справа ---
        int& cmTab = commandManagerTab();
        const char* cmTabs[4] = {
            _TR("Model", "Модель"),
            _TR("Simulation", "Исследование"),
            _TR("Flow (LBM)", "Поток (LBM)"),
            _TR("View", "Вид")
        };

        ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(10.0f, 2.0f));
        ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 2.0f);
        for (int i = 0; i < 4; ++i) {
            if (i > 0) ImGui::SameLine(0.0f, 4.0f);
            const bool active = (cmTab == i);
            ImGui::PushStyleColor(ImGuiCol_Button, active ? p.bgPanel : ImVec4(0, 0, 0, 0));
            ImGui::PushStyleColor(ImGuiCol_ButtonHovered, p.bgHeaderHover);
            ImGui::PushStyleColor(ImGuiCol_ButtonActive, p.bgHeaderActive);
            ImGui::PushStyleColor(ImGuiCol_Text, active ? p.accent : p.textMuted);
            const ImVec2 btnPos = ImGui::GetCursorScreenPos();
            char tid[32];
            std::snprintf(tid, sizeof(tid), "%s##cmTab%d", cmTabs[i], i);
            if (ImGui::Button(tid, ImVec2(0.0f, 20.0f))) {
                cmTab = i;
                if (i == 1 && st.workspace != 1) st.workspace = 1;
                else if (i == 0 && st.workspace != 0) st.workspace = 0;
            }
            if (active) {
                const ImVec2 btnMax = ImGui::GetItemRectMax();
                ImGui::GetWindowDrawList()->AddRectFilled(
                    ImVec2(btnPos.x, btnMax.y - 2.0f),
                    ImVec2(btnMax.x, btnMax.y),
                    toU32(p.accent));
            }
            ImGui::PopStyleColor(4);
        }
        ImGui::PopStyleVar(2);

        // Правый блок быстрых переключателей: Split, Layout, Theme
        const char* splitLabels[3] = {
            _TR("Single", "Один вид"),
            _TR("Split: Plots", "Сплит: Графики"),
            _TR("Split: Table", "Сплит: Таблица")
        };
        const char* layoutLbl = (st.layoutPreset == 0) ? _TR("Manager", "Менеджер") : "3-Pane";
        const char* themeLbl  = (st.theme == ThemeSolidWorksLight)
                                ? _TR("Light", "Светлая") : _TR("Dark", "Тёмная");
        const float fpx = ImGui::GetStyle().FramePadding.x;
        const float rightTotalW =
            (ImGui::CalcTextSize(splitLabels[st.centerSplit % 3]).x + fpx * 2.0f) +
            (ImGui::CalcTextSize(layoutLbl).x + fpx * 2.0f) +
            (ImGui::CalcTextSize(themeLbl).x + fpx * 2.0f) + 24.0f;
        const float winRight = ImGui::GetWindowPos().x + ImGui::GetWindowWidth() - 8.0f;
        if (winRight - rightTotalW > ImGui::GetItemRectMax().x + 12.0f) {
            ImGui::SameLine();
            ImGui::SetCursorScreenPos(ImVec2(winRight - rightTotalW, ImGui::GetItemRectMin().y));
            ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(8.0f, 2.0f));
            if (ImGui::SmallButton(splitLabels[st.centerSplit % 3])) {
                st.centerSplit = (st.centerSplit + 1) % 3;
                uiCenterSplit = st.centerSplit;
            }
            ImGui::SameLine(0.0f, 4.0f);
            if (ImGui::SmallButton(layoutLbl)) {
                st.layoutPreset = (st.layoutPreset == 0) ? 1 : 0;
                uiLayoutPreset = st.layoutPreset;
            }
            ImGui::SameLine(0.0f, 4.0f);
            if (ImGui::SmallButton(themeLbl)) {
                setThemeAndApply(st, st.theme == ThemeGraphiteDark ? ThemeSolidWorksLight : ThemeGraphiteDark, true);
            }
            ImGui::PopStyleVar();
        }

        // Тонкая разделительная линия между строкой вкладок и лентой команд
        {
            const float wx = ImGui::GetWindowPos().x;
            const float wy = ImGui::GetCursorScreenPos().y + 1.0f;
            ImGui::GetWindowDrawList()->AddLine(ImVec2(wx, wy), ImVec2(wx + ImGui::GetWindowWidth(), wy),
                                                toU32(p.border), 1.0f);
            ImGui::Dummy(ImVec2(0.0f, 3.0f));
        }

        // --- Нижняя строка CommandManager: команды активной вкладки ---
        if (cmTab == 0) {
            // Модель
            if (toolbarButton("cm_open", IconKind::Open, _TR("Open STL", "Открыть STL"), false, st.theme,
                              _TR("Open STL model (Ctrl+O)", "Открыть STL модель (Ctrl+O)"))) {
                openFileAction();
            }
            ImGui::SameLine(0.0f, 4.0f);
            if (toolbarButton("cm_sync", IconKind::Reset, _TR("Rebuild", "Перестроить"), false, st.theme,
                              _TR("Rebuild geometry & voxel mesh", "Перестроить воксельную сетку модели"))) {
                caeSyncGeometry();
            }
            ImGui::SameLine(0.0f, 4.0f);
            if (toolbarButton("cm_shot", IconKind::Camera, _TR("Capture", "Снимок"), false, st.theme,
                              _TR("Save viewport screenshot (F5)", "Сохранить снимок окна (F5)"))) {
                aeroScreenshotRequested = true;
            }

            drawSep(24.0f);

            const bool lbmOn = lbmParams.enabled;
            if (toolbarButton("cm_run", lbmOn ? IconKind::Pause : IconKind::Play,
                              lbmOn ? _TR("Pause Flow", "Пауза") : _TR("Run Flow", "Запуск"),
                              lbmOn, st.theme,
                              _TR("Toggle LBM airflow solver", "Запуск/пауза решателя LBM"))) {
                toggleLbmAction();
            }
            ImGui::SameLine(0.0f, 4.0f);
            if (toolbarButton("cm_stream", IconKind::Streamlines, _TR("Streamlines", "Линии тока"),
                              showStreamlines, st.theme, _TR("Toggle streamlines (F3)", "Линии тока (F3)"))) {
                showStreamlines = !showStreamlines;
                if (showStreamlines) computeStreamlines();
            }
            ImGui::SameLine(0.0f, 4.0f);
            if (toolbarButton("cm_slice", IconKind::Slice, _TR("Section Slice", "Срез"),
                              showSlicePlane, st.theme, _TR("Toggle CFD slice plane (F4)", "Срез поля (F4)"))) {
                showSlicePlane = !showSlicePlane;
                aeroShowSlice = showSlicePlane;
            }
            ImGui::SameLine(0.0f, 4.0f);
            if (toolbarButton("cm_cp", IconKind::Forces, _TR("Pressure Cp", "Давление Cp"),
                              showPressure, st.theme, _TR("Toggle surface Cp map (F2)", "Карта давления Cp (F2)"))) {
                showPressure = !showPressure;
                updateVertexColors();
            }

            drawSep(24.0f);

            if (toolbarButton("cm_fit", IconKind::Camera, _TR("Zoom to Fit", "Вписать"), false, st.theme,
                              _TR("Zoom to fit model", "Вписать модель в экран"))) {
                applyCameraPreset(6);
            }
            ImGui::SameLine(0.0f, 4.0f);
            if (toolbarButton("cm_iso", IconKind::Mesh, _TR("Isometric", "Изометрия"), false, st.theme,
                              _TR("Isometric view", "Изометрический вид"))) {
                applyCameraPreset(5);
            }
        } else if (cmTab == 1) {
            // Исследование (FEM / Study)
            if (toolbarButton("cm_st_sync", IconKind::Open, _TR("Sync Geometry", "Геометрия"), false, st.theme)) {
                caeSyncGeometry();
                st.workspace = 1;
            }
            ImGui::SameLine(0.0f, 4.0f);
            if (toolbarButton("cm_st_mesh", IconKind::Mesh, _TR("Create Mesh", "Сетка"), false, st.theme)) {
                st.workspace = 1;
                caeView().studySel = CAE_STUDY_MESH;
                caeBuildMesh();
            }
            ImGui::SameLine(0.0f, 4.0f);
            if (toolbarButton("cm_st_solve", IconKind::Play, _TR("Run Study", "Рассчитать"), false, st.theme,
                              _TR("Solve FEM study (Ctrl+Enter)", "Выполнить расчёт МКЭ (Ctrl+Enter)"))) {
                st.workspace = 1;
                if (ImGui::GetIO().BackendPlatformUserData != nullptr) caeSolveStartAsync(true);
                else caeSolve(true);
            }
            drawSep(24.0f);
            if (toolbarButton("cm_st_mat", IconKind::Solver, _TR("Material", "Материал"),
                              st.workspace == 1 && caeView().studySel == CAE_STUDY_MATERIALS, st.theme)) {
                st.workspace = 1; caeView().studySel = CAE_STUDY_MATERIALS;
            }
            ImGui::SameLine(0.0f, 4.0f);
            if (toolbarButton("cm_st_res", IconKind::Spreadsheet, _TR("Results", "Результаты"),
                              st.workspace == 2, st.theme)) {
                st.workspace = 2;
            }
            ImGui::SameLine(0.0f, 4.0f);
            if (toolbarButton("cm_st_csv", IconKind::Apply, _TR("Export CSV", "Экспорт CSV"), false, st.theme)) {
                caeExportCSV();
            }
        } else if (cmTab == 2) {
            // Поток (LBM)
            const bool lbmOn = lbmParams.enabled;
            if (toolbarButton("cm_lbm_run", lbmOn ? IconKind::Pause : IconKind::Play,
                              lbmOn ? _TR("Pause", "Пауза") : _TR("Run", "Пуск"), lbmOn, st.theme)) {
                toggleLbmAction();
            }
            ImGui::SameLine(0.0f, 4.0f);
            if (toolbarButton("cm_lbm_step", IconKind::Step, _TR("Step", "Шаг"), false, st.theme)) {
                if (!lbmInitialized) initLBM();
                if (lbmInitialized) stepLBMCPU(1);
            }
            ImGui::SameLine(0.0f, 4.0f);
            if (toolbarButton("cm_lbm_rst", IconKind::Reset, _TR("Reset", "Сброс"), false, st.theme)) {
                if (lbmInitialized) shutdownLBM();
                if (!g_vertices.empty()) lbmActivateWithPrecompute(8);
                computeStreamlines();
                updateVertexColors();
            }
            drawSep(24.0f);
            if (toolbarButton("cm_lbm_str", IconKind::Streamlines, _TR("Streams", "Линии"), showStreamlines, st.theme)) {
                showStreamlines = !showStreamlines;
                if (showStreamlines) computeStreamlines();
            }
            ImGui::SameLine(0.0f, 4.0f);
            if (toolbarButton("cm_lbm_prt", IconKind::Particles, _TR("Particles", "Частицы"), aeroShowStreaklines, st.theme)) {
                aeroShowStreaklines = !aeroShowStreaklines;
            }
            ImGui::SameLine(0.0f, 4.0f);
            if (toolbarButton("cm_lbm_vrt", IconKind::Vortex, _TR("Vortices", "Вихри"),
                              aeroShowVortices || aeroShowVortexTubes, st.theme)) {
                const bool nv = !(aeroShowVortices || aeroShowVortexTubes);
                aeroShowVortices = nv;
                aeroShowVortexTubes = nv;
            }
            ImGui::SameLine(0.0f, 4.0f);
            if (toolbarButton("cm_lbm_slc", IconKind::Slice, _TR("Slice", "Срез"), showSlicePlane, st.theme)) {
                showSlicePlane = !showSlicePlane;
                aeroShowSlice = showSlicePlane;
            }
            ImGui::SameLine(0.0f, 4.0f);
            if (toolbarButton("cm_lbm_cp", IconKind::Forces, "Cp", showPressure, st.theme)) {
                showPressure = !showPressure;
                updateVertexColors();
            }
            drawSep(24.0f);
            if (toolbarButton("cm_lbm_set", IconKind::Solver, _TR("Solver Setup", "Параметры"),
                              st.workspace == 0 && uiSelectedLeaf == 16, st.theme)) {
                st.workspace = 0; uiSelectedLeaf = 16;
            }
        } else {
            // Вид и вывод
            auto camBtn = [&](const char* lbl, int preset) {
                if (ImGui::SmallButton(lbl)) applyCameraPreset(preset);
                ImGui::SameLine(0.0f, 4.0f);
            };
            camBtn("+X", 0); camBtn("-X", 1); camBtn("+Y", 2);
            camBtn("-Y", 3); camBtn("+Z", 4); camBtn("Iso", 5); camBtn(_TR("Fit", "Вписать"), 6);
            drawSep(24.0f);
            if (toolbarButton("cm_v_model", IconKind::Mesh, _TR("Model", "Модель"), showModel, st.theme))
                showModel = !showModel;
            ImGui::SameLine(0.0f, 4.0f);
            if (toolbarButton("cm_v_axes", IconKind::Split, _TR("Axes", "Оси"), showAxes, st.theme))
                showAxes = !showAxes;
            ImGui::SameLine(0.0f, 4.0f);
            if (toolbarButton("cm_v_legend", IconKind::Spreadsheet, _TR("Legend", "Шкала"), showColorLegend, st.theme))
                showColorLegend = !showColorLegend;
        }
        ImGui::NewLine();
        return;
    }

    // Компактный однострочный fallback (если toolbarH < 48px)
    if (toolbarButton("tb_open", IconKind::Open, _TR("Open", "Открыть"), false, st.theme,
                      _TR("Open STL model (Ctrl+O)", "Открыть STL модель (Ctrl+O)"))) {
        openFileAction();
    }
    ImGui::SameLine(0.0f, 4.0f);
    if (toolbarButton("tb_shot", IconKind::Camera, nullptr, false, st.theme,
                      _TR("Screenshot (F5)", "Скриншот (F5)"))) {
        aeroScreenshotRequested = true;
    }
    drawSep(22.0f);
    const bool lbmOn = lbmParams.enabled;
    if (toolbarButton("tb_run", lbmOn ? IconKind::Pause : IconKind::Play,
                      lbmOn ? _TR("Pause", "Пауза") : _TR("Run", "Пуск"),
                      lbmOn, st.theme)) {
        toggleLbmAction();
    }
    ImGui::SameLine(0.0f, 4.0f);
    if (toolbarButton("tb_slice", IconKind::Slice, _TR("Slice", "Срез"), showSlicePlane, st.theme)) {
        showSlicePlane = !showSlicePlane;
        aeroShowSlice = showSlicePlane;
    }
    ImGui::SameLine(0.0f, 4.0f);
    if (toolbarButton("tb_stream", IconKind::Streamlines, _TR("Streams", "Линии"), showStreamlines, st.theme)) {
        showStreamlines = !showStreamlines;
        if (showStreamlines) computeStreamlines();
    }
    ImGui::SameLine(0.0f, 4.0f);
    if (toolbarButton("tb_cp", IconKind::Forces, "Cp", showPressure, st.theme)) {
        showPressure = !showPressure;
        updateVertexColors();
    }
    ImGui::NewLine();
}

// Дерево FeatureManager для рабочего пространства «Модель».
inline void drawPipelineBrowser(UiLayoutState& st) {
    char modelLabel[128];
    if (!g_vertices.empty()) {
        std::string shortName = aeroModelPath;
        const size_t slash = shortName.find_last_of("/\\");
        if (slash != std::string::npos) shortName = shortName.substr(slash + 1);
        if (shortName.empty()) shortName = _TR("Part1", "Деталь1");
        std::snprintf(modelLabel, sizeof(modelLabel), "%s (%.3f m)", shortName.c_str(), maxDim);
    } else {
        std::snprintf(modelLabel, sizeof(modelLabel), "%s", _TR("No geometry loaded", "Нет геометрии"));
    }

    if (pipelineRow("pl_model", 0, IconKind::Mesh, modelLabel, uiSelectedLeaf == 15,
                    true, &showModel, st.theme, g_vertices.empty() ? 0 : 1)) {
        uiSelectedLeaf = 15;
    }

    char voxLabel[96];
    std::snprintf(voxLabel, sizeof(voxLabel), "%s (%dx%dx%d)",
                  _TR("Voxel Domain", "Расчётный домен"), g_voxNx, g_voxNy, g_voxNz);
    if (pipelineRow("pl_voxel", 1, IconKind::Mesh, voxLabel, uiSelectedLeaf == 14,
                    true, &showObstacle, st.theme, g_voxNx > 0 ? 1 : 0)) {
        uiSelectedLeaf = 14;
    }

    char lbmLabel[96];
    const char* modeName = (lbmParams.collisionMode == 2) ? "MRT+WALE"
                         : (lbmParams.collisionMode == 1) ? "TRT"
                         : (lbmParams.collisionMode == 3) ? "Reg" : "BGK";
    std::snprintf(lbmLabel, sizeof(lbmLabel), "Flow LBM [%s] %dx%dx%d", modeName, lbmNx, lbmNy, lbmNz);
    int lbmStatus = lbmInitialized ? (lbmParams.enabled ? 2 : 1) : 0;
    if (lbmNegativePops > 0 || lbmBadPops > 0 || lbmULimited > 0) lbmStatus = 3;
    char stepBadge[24];
    std::snprintf(stepBadge, sizeof(stepBadge), "#%d", lbmCurrentStep);
    const bool prevLbmOn = lbmParams.enabled;
    if (pipelineRow("pl_lbm", 1, IconKind::Solver, lbmLabel, uiSelectedLeaf == 16,
                    true, &lbmParams.enabled, st.theme, lbmStatus,
                    lbmInitialized ? stepBadge : nullptr)) {
        uiSelectedLeaf = 16;
    }
    if (lbmParams.enabled && !prevLbmOn && !g_vertices.empty()) {
        lbmActivateWithPrecompute(8);
        if (showStreamlines) computeStreamlines();
        updateVertexColors();
    } else if (lbmParams.enabled && !lbmInitialized && !g_vertices.empty() &&
               !g_voxelDialogPending && g_voxelBuildError.empty()) {
        static const float* s_lastAutoInitVertPtr = nullptr;
        static int s_lastAutoInitCount = -1;
        if (s_lastAutoInitVertPtr != g_vertices.data() || s_lastAutoInitCount != modelVertexCount) {
            s_lastAutoInitVertPtr = g_vertices.data();
            s_lastAutoInitCount = modelVertexCount;
            lbmActivateWithPrecompute(8);
            if (showStreamlines) computeStreamlines();
            updateVertexColors();
        }
    }

    bool prevPressure = showPressure;
    if (pipelineRow("pl_cp", 2, IconKind::Forces, _TR("Surface Cp / Forces", "Давление Cp / Силы"),
                    uiSelectedLeaf == 13, true, &showPressure, st.theme, 0)) {
        uiSelectedLeaf = 13;
    }
    if (showPressure != prevPressure) updateVertexColors();

    bool prevSlice = showSlicePlane;
    if (pipelineRow("pl_slice", 2, IconKind::Slice, _TR("Section Plot (|V|/p)", "Срез поля (|V|/p)"),
                    uiSelectedLeaf == 25, true, &showSlicePlane, st.theme, 0)) {
        uiSelectedLeaf = 25;
    }
    if (showSlicePlane != prevSlice) aeroShowSlice = showSlicePlane;

    bool prevStreams = showStreamlines;
    char stLabel[64];
    std::snprintf(stLabel, sizeof(stLabel), "%s (%d)", _TR("Flow Trajectories", "Линии тока"), numStreamlines);
    if (pipelineRow("pl_streams", 2, IconKind::Streamlines, stLabel, uiSelectedLeaf == 12,
                    true, &showStreamlines, st.theme, 0)) {
        uiSelectedLeaf = 12;
    }
    if (showStreamlines != prevStreams && showStreamlines) computeStreamlines();

    if (pipelineRow("pl_parts", 2, IconKind::Particles, _TR("Particle Traces", "Треки частиц"),
                    uiSelectedLeaf == 6, true, &aeroShowStreaklines, st.theme, 0)) {
        uiSelectedLeaf = 6;
    }

    bool vortexToggle = aeroShowVortices || aeroShowVortexTubes;
    if (pipelineRow("pl_vortex", 2, IconKind::Vortex, _TR("Vortex Cores (Q)", "Вихри (Q-критерий)"),
                    uiSelectedLeaf == 6, true, &vortexToggle, st.theme, 0)) {
        uiSelectedLeaf = 6;
    }
    if (vortexToggle != (aeroShowVortices || aeroShowVortexTubes)) {
        aeroShowVortices = vortexToggle;
        aeroShowVortexTubes = vortexToggle;
    }

    if (pipelineRow("pl_flow", 1, IconKind::Play, _TR("Boundary Conditions", "Поток и граничные условия"),
                    uiSelectedLeaf == 9, false, nullptr, st.theme, 0)) {
        uiSelectedLeaf = 9;
    }
}

// Снэпшот ключевых параметров для PropertyManager.
struct PropertiesSnapshot {
    bool  valid = false;
    float flowSpeed = 0.0f;
    float flowAzimuth = 0.0f;
    float flowElevation = 0.0f;
    float tau = 0.51f;
    float padding = 0.25f;
    int   voxelRes = 48;
    int   collisionMode = 2;
    int   numStreams = 200;
    int   streamSteps = 120;
    float streamStep = 0.04f;

    void capture() {
        valid = true;
        flowSpeed = ::flowSpeed;
        flowAzimuth = ::flowAzimuth;
        flowElevation = ::flowElevation;
        tau = lbmParams.tau;
        padding = lbmParams.domainPadding;
        voxelRes = voxelResolution;
        collisionMode = lbmParams.collisionMode;
        numStreams = numStreamlines;
        streamSteps = streamlineSteps;
        streamStep = streamlineStepSize;
    }

    bool needsReinit() const {
        if (!valid) return false;
        return std::fabs(flowSpeed - ::flowSpeed) > 1e-4f ||
               std::fabs(flowAzimuth - ::flowAzimuth) > 1e-3f ||
               std::fabs(flowElevation - ::flowElevation) > 1e-3f ||
               std::fabs(tau - lbmParams.tau) > 1e-5f ||
               std::fabs(padding - lbmParams.domainPadding) > 1e-4f ||
               collisionMode != lbmParams.collisionMode;
    }

    bool dirty() const {
        return needsReinit() || voxelRes != voxelResolution ||
               numStreams != numStreamlines || streamSteps != streamlineSteps ||
               std::fabs(streamStep - streamlineStepSize) > 1e-4f;
    }
};

inline PropertiesSnapshot& propertiesSnapshot() {
    static PropertiesSnapshot s;
    if (!s.valid) s.capture();
    return s;
}

// Заголовочная панель PropertyManager в стиле SolidWorks (OK / Отмена + статус).
inline void drawPropertiesActionBar(int workspace, int themeId) {
    PropertiesSnapshot& snap = propertiesSnapshot();
    const ThemePalette& p = themePalette(themeId);
    const bool isDirty = snap.dirty();

    if (isDirty) {
        ImGui::PushStyleColor(ImGuiCol_Button, p.applyReady);
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, p.applyHover);
        ImGui::PushStyleColor(ImGuiCol_Text, p.textOnAccent);
    }
    if (ImGui::Button(_TR("Apply", "Применить"), ImVec2(96.0f, 24.0f))) {
        if (workspace == 0) {
            updateFlowParams();
            if (snap.voxelRes != voxelResolution && !g_vertices.empty()) {
                reloadActiveModel();
                caeSyncGeometry();
            }
            if (!g_vertices.empty() && lbmParams.enabled && (snap.needsReinit() || !lbmInitialized)) {
                shutdownLBM();
                lbmActivateWithPrecompute(8);
            }
            if (showStreamlines) computeStreamlines();
            updateVertexColors();
            snap.capture();
            debugLogAction("свойства", "Apply: параметры потока/LBM/линий тока применены");
        } else if (workspace == 1) {
            caeSolve(true);
            snap.capture();
        } else {
            caeApplyFieldToGeometry();
            snap.capture();
        }
    }
    if (isDirty) ImGui::PopStyleColor(3);
    if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip("%s", _TR("Apply modified solver, flow or display parameters",
                                    "Применить изменённые параметры сетки, решателя или визуализации"));
    }

    ImGui::SameLine(0.0f, 4.0f);
    if (ImGui::Button(_TR("Reset", "Сбросить"), ImVec2(80.0f, 24.0f))) {
        if (workspace == 0 && snap.valid) {
            flowSpeed = snap.flowSpeed;
            flowAzimuth = snap.flowAzimuth;
            flowElevation = snap.flowElevation;
            lbmParams.tau = snap.tau;
            lbmParams.domainPadding = snap.padding;
            voxelResolution = snap.voxelRes;
            lbmParams.collisionMode = snap.collisionMode;
            numStreamlines = snap.numStreams;
            streamlineSteps = snap.streamSteps;
            streamlineStepSize = snap.streamStep;
            updateFlowParams();
        } else {
            snap.capture();
        }
    }
    ImGui::SameLine(0.0f, 8.0f);
    if (isDirty) {
        ImGui::TextColored(p.warnCol, "%s", _TR("Modified", "Изменено"));
    } else {
        ImGui::TextDisabled("%s", _TR("Synced", "Применено"));
    }
    ImGui::Separator();
}

// Вторичный вид в центре при Split View (3D | Сходимость или 3D | Таблица).
inline void drawSecondaryCenterView(UiLayoutState& st) {
    const ThemePalette& p = themePalette(st.theme);
    const int n = timelapseFrameCount();
    if (st.centerSplit == 1) {
        ImGui::TextColored(p.textMuted, "%s (%d %s)",
                           _TR("Convergence and forces", "Мониторинг сходимости и сил"),
                           n, _TR("frames", "кадров"));
        ImGui::Separator();
        const int maxPts = 240;
        const int take = std::min(n, maxPts);
        std::vector<float> vDrag, vLift, vRes, vVmax;
        vDrag.reserve(take); vLift.reserve(take); vRes.reserve(take); vVmax.reserve(take);
        TLFrame f;
        for (int i = n - take; i < n; ++i) {
            if (!timelapseGetFrame(i, &f)) continue;
            vDrag.push_back(std::sqrt(f.drag[0]*f.drag[0] + f.drag[1]*f.drag[1] + f.drag[2]*f.drag[2]));
            vLift.push_back(f.lift[1]);
            vRes.push_back(f.residualRho);
            vVmax.push_back(f.lbmVmax);
        }
        const float ch = std::max(56.0f, (ImGui::GetContentRegionAvail().y - 108.0f) / 4.0f);
        // Один ведущий акцент (p.accent), остальные серии в спокойных нейтрально-семантических тонах
        drawEngineeringPlot(_TR("Residual RMS", "Остаток RMS"), vRes.data(), (int)vRes.size(),
                            toU32(p.accent), ch, st.theme, "");
        drawEngineeringPlot(_TR("|Drag|", "|Сопр.|"), vDrag.data(), (int)vDrag.size(),
                            toU32(p.errCol), ch, st.theme, "N");
        drawEngineeringPlot(_TR("Lift Y", "Подъёмная Y"), vLift.data(), (int)vLift.size(),
                            toU32(p.okCol), ch, st.theme, "N");
        drawEngineeringPlot(_TR("Max |V|", "Макс. |V|"), vVmax.data(), (int)vVmax.size(),
                            toU32(p.textMuted), ch, st.theme, "m/s");
    } else {
        ImGui::TextColored(p.textMuted, "%s",
                           _TR("Telemetry table — LBM and forces",
                               "Таблица величин — LBM и аэродинамические силы"));
        ImGui::Separator();
        const ImGuiTableFlags tf = ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg |
                                   ImGuiTableFlags_ScrollY | ImGuiTableFlags_Resizable;
        if (ImGui::BeginTable("##pvSpreadSheet", 6, tf)) {
            ImGui::TableSetupScrollFreeze(0, 1);
            ImGui::TableSetupColumn(_TR("Step", "Шаг"));
            ImGui::TableSetupColumn("AvgRho");
            ImGui::TableSetupColumn(_TR("|Drag| N", "|Сопр.| Н"));
            ImGui::TableSetupColumn(_TR("Lift N", "Подъём. Н"));
            ImGui::TableSetupColumn("Max |V|");
            ImGui::TableSetupColumn(_TR("Residual", "Остаток"));
            ImGui::TableHeadersRow();

            const int rows = std::min(n, 120);
            TLFrame f;
            for (int k = 0; k < rows; ++k) {
                const int idx = n - 1 - k;
                if (!timelapseGetFrame(idx, &f)) continue;
                const float d = std::sqrt(f.drag[0]*f.drag[0] + f.drag[1]*f.drag[1] + f.drag[2]*f.drag[2]);
                ImGui::TableNextRow();
                ImGui::TableNextColumn(); ImGui::Text("%d", f.lbmStep);
                ImGui::TableNextColumn(); ImGui::Text("%.5f", f.lbmRho);
                ImGui::TableNextColumn(); ImGui::Text("%.5f", d);
                ImGui::TableNextColumn(); ImGui::Text("%.5f", f.lift[1]);
                ImGui::TableNextColumn(); ImGui::Text("%.3f", f.lbmVmax);
                ImGui::TableNextColumn(); ImGui::Text("%.2e", f.residualRho);
            }
            ImGui::EndTable();
        }
    }
}

// Оверлеи 3D-вьюпорта SolidWorks:
//   1) Heads-up View Toolbar сверху по центру вьюпорта
//   2) Триада осей XYZ в левом нижнем углу
//   3) Инженерная цветовая шкала (Colorbar) справа снизу
inline void drawViewportOverlays(const UiRect& vp, int themeId) {
    if (!vp.valid() || vp.w < 140.0f || vp.h < 140.0f) return;
    const ThemePalette& p = themePalette(themeId);
    ImDrawList* dl = ImGui::GetBackgroundDrawList();

    // 1) SolidWorks Heads-up View Toolbar (внутри 3D-окна, сверху по центру)
    if (vp.w >= 420.0f && vp.h >= 220.0f) {
        const float barW = 392.0f;
        const float barH = 32.0f;
        const float bx = vp.x + (vp.w - barW) * 0.5f;
        const float by = vp.y + 8.0f;

        ImGui::SetNextWindowPos(ImVec2(bx, by));
        ImGui::SetNextWindowSize(ImVec2(barW, barH));
        ImGui::SetNextWindowSizeConstraints(ImVec2(barW, barH), ImVec2(barW, barH));
        ImGui::PushStyleColor(ImGuiCol_WindowBg, p.overlayBg);
        ImGui::PushStyleColor(ImGuiCol_Border, p.overlayBorder);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 4.0f);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 1.0f);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(6.0f, 4.0f));
        const ImGuiWindowFlags hf = ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoResize |
                                    ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoTitleBar |
                                    ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse |
                                    ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoFocusOnAppearing |
                                    ImGuiWindowFlags_NoNav;
        if (ImGui::Begin("##SwHeadsUpToolbar", nullptr, hf)) {
            if (toolbarButton("hu_fit", IconKind::Camera, _TR("Fit", "Вписать"), false, themeId,
                              _TR("Zoom to fit model", "Вписать модель в экран"))) {
                applyCameraPreset(6);
            }
            ImGui::SameLine(0.0f, 4.0f);
            if (ImGui::SmallButton("Iso")) applyCameraPreset(5);
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", _TR("Isometric view", "Изометрия"));
            ImGui::SameLine(0.0f, 4.0f);
            if (ImGui::SmallButton("+X")) applyCameraPreset(0);
            ImGui::SameLine(0.0f, 2.0f);
            if (ImGui::SmallButton("+Y")) applyCameraPreset(2);
            ImGui::SameLine(0.0f, 2.0f);
            if (ImGui::SmallButton("+Z")) applyCameraPreset(4);

            ImGui::SameLine(0.0f, 8.0f);
            if (toolbarButton("hu_cp", IconKind::Forces, nullptr, showPressure, themeId,
                              _TR("Surface Cp (F2)", "Давление Cp (F2)"))) {
                showPressure = !showPressure;
                updateVertexColors();
            }
            ImGui::SameLine(0.0f, 4.0f);
            if (toolbarButton("hu_sl", IconKind::Slice, nullptr, showSlicePlane, themeId,
                              _TR("Section slice (F4)", "Срез поля (F4)"))) {
                showSlicePlane = !showSlicePlane;
                aeroShowSlice = showSlicePlane;
            }
            ImGui::SameLine(0.0f, 4.0f);
            if (toolbarButton("hu_st", IconKind::Streamlines, nullptr, showStreamlines, themeId,
                              _TR("Streamlines (F3)", "Линии тока (F3)"))) {
                showStreamlines = !showStreamlines;
                if (showStreamlines) computeStreamlines();
            }
            ImGui::SameLine(0.0f, 4.0f);
            if (toolbarButton("hu_ax", IconKind::Split, nullptr, showAxes, themeId,
                              _TR("Coordinate triad", "Триада осей"))) {
                showAxes = !showAxes;
            }
        }
        ImGui::End();
        ImGui::PopStyleVar(3);
        ImGui::PopStyleColor(2);
    }

    // 2) Триада осей XYZ в левом нижнем углу 3D-вида
    if (showAxes) {
        const ImVec2 gizmoPos(vp.x + 44.0f, vp.y + vp.h - 44.0f);
        drawOrientationGizmo(dl, gizmoPos, 24.0f, yaw, pitch, themeId);
    }

    // 3) Инженерная шкала значений (Colorbar)
    if (showColorLegend && !g_vertices.empty() && vp.w > 260.0f && vp.h > 260.0f &&
        (showSlicePlane || showStreamlines || showPressure)) {
        const float barW = 16.0f, barH = 160.0f;
        const float x0 = vp.x + vp.w - 92.0f;
        const float y0 = vp.y + vp.h - barH - 24.0f;
        const ImVec2 box0(x0 - 8.0f, y0 - 24.0f);
        const ImVec2 box1(x0 + barW + 64.0f, y0 + barH + 12.0f);
        dl->AddRectFilled(box0, box1, toU32(p.overlayBg), 4.0f);
        dl->AddRect(box0, box1, toU32(p.overlayBorder), 4.0f);

        const char* title = showPressure && !showSlicePlane && !showStreamlines
                            ? "Cp" : _TR("|V| (m/s)", "|V| (м/с)");
        dl->AddText(ImVec2(x0 - 2.0f, y0 - 20.0f), toU32(p.textPrimary), title);

        const int segs = 32;
        for (int i = 0; i < segs; ++i) {
            float t = 1.0f - (float)i / (float)(segs - 1);
            glm::vec3 c(0.0f);
            if (showPressure && !showSlicePlane && !showStreamlines && aeroVisMode == AeroVisMode::Pressure) {
                float lo = aeroCpAutoRange ? g_cpLo : aeroCpMin;
                float hi = aeroCpAutoRange ? g_cpHi : aeroCpMax;
                if (!(hi - lo > 1e-4f)) { lo = -2.0f; hi = 2.0f; }
                c = pressureColorInRange(lo + (hi - lo) * t, lo, hi);
            } else {
                c = getVelocityMagnitudeColor(t, 1.0f);
            }
            ImU32 col = IM_COL32((int)(std::clamp(c.x, 0.0f, 1.0f) * 255.0f),
                                 (int)(std::clamp(c.y, 0.0f, 1.0f) * 255.0f),
                                 (int)(std::clamp(c.z, 0.0f, 1.0f) * 255.0f), 255);
            float sy0 = y0 + (barH * i) / segs;
            float sy1 = y0 + (barH * (i + 1)) / segs + 0.5f;
            dl->AddRectFilled(ImVec2(x0, sy0), ImVec2(x0 + barW, sy1), col);
        }
        dl->AddRect(ImVec2(x0, y0), ImVec2(x0 + barW, y0 + barH), toU32(p.borderStrong));

        float vMin = 0.0f, vMax = 1.0f;
        if (showPressure && !showSlicePlane && !showStreamlines && aeroVisMode == AeroVisMode::Pressure) {
            vMin = aeroCpAutoRange ? g_cpLo : aeroCpMin;
            vMax = aeroCpAutoRange ? g_cpHi : aeroCpMax;
        } else {
            aeroEffectiveSpeedRange(vMin, vMax);
        }
        for (int k = 0; k <= 4; ++k) {
            float frac = 1.0f - 0.25f * k;
            float val = vMin + (vMax - vMin) * frac;
            float ty = y0 + (barH * k) / 4.0f - 6.0f;
            dl->AddLine(ImVec2(x0 + barW, y0 + (barH * k) / 4.0f),
                        ImVec2(x0 + barW + 4.0f, y0 + (barH * k) / 4.0f), toU32(p.borderStrong));
            char lbl[32];
            std::snprintf(lbl, sizeof(lbl), "%.2f", val);
            dl->AddText(ImVec2(x0 + barW + 8.0f, ty), toU32(p.textPrimary), lbl);
        }
    }
}

} // namespace aeroui

#endif // AEROS_WORKBENCH_H
