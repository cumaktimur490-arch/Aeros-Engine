#ifndef AEROS_WORKBENCH_H
#define AEROS_WORKBENCH_H
// =====================================================
// AeroUI Workbench — рабочая среда в стиле ParaView / инженерных CAE:
//   * Главная панель инструментов (файл, LBM, камера +X/-X/+Y/-Y/+Z/Iso/Fit,
//     поле отображения, Split View, раскладка ParaView/3-Pane, тема Dark/Light)
//   * Pipeline Browser (иерархия источников/фильтров с векторными глазками)
//   * Панель Properties с Apply / Reset
//   * Вторичный сплит-вид (Convergence Plots / SpreadSheet View)
//   * Оверлеи 3D-вида: XYZ-ориентатор и инженерный Colorbar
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

// Применить тему и подстроить цвет фона 3D-сцены, если он совпадает со стандартным
// или при явном переключении Dark <-> Light.
inline void setThemeAndApply(UiLayoutState& st, int newTheme, bool syncViewportBg = true) {
    newTheme = (newTheme == ThemeParaViewLight) ? ThemeParaViewLight : ThemeGraphiteDark;
    uiTheme = newTheme;
    st.theme = newTheme;
    applyTheme(newTheme);
    if (syncViewportBg) {
        bgColor = themePalette(newTheme).suggestedViewportBg;
    }
}

// Быстрые пресеты камеры ParaView: 0=+X, 1=-X, 2=+Y, 3=-Y, 4=+Z, 5=Iso, 6=Fit
inline void applyCameraPreset(int preset) {
    const float dim = (maxDim > 1e-4f) ? maxDim : 1.0f;
    const float dist = dim * 2.2f;
    if (preset == 0)      { yaw = 180.0f; pitch = 0.0f; }    // +X
    else if (preset == 1) { yaw = 0.0f;   pitch = 0.0f; }    // -X
    else if (preset == 2) { yaw = -90.0f; pitch = -89.0f; }  // +Y (сверху)
    else if (preset == 3) { yaw = -90.0f; pitch = 89.0f; }   // -Y (снизу)
    else if (preset == 4) { yaw = -90.0f; pitch = 0.0f; }    // +Z
    else if (preset == 5) { yaw = -135.0f; pitch = -24.0f; } // Iso
    // Fit (6) сохраняет текущие yaw/pitch и центрирует дистанцию

    const float yr = glm::radians(yaw);
    const float pr = glm::radians(pitch);
    glm::vec3 front(std::cos(yr) * std::cos(pr), std::sin(pr), std::sin(yr) * std::cos(pr));
    const float fl = glm::length(front);
    front = (fl > 1e-6f) ? (front / fl) : glm::vec3(0.0f, 0.0f, -1.0f);
    cameraFront = front;
    cameraUp = glm::vec3(0.0f, 1.0f, 0.0f);
    cameraPos = center - front * dist;
}

// v1.46.0 / v1.47.0 — закладки камеры (4 слота, сохраняются в aeros_settings.ini)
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

// Главная панель инструментов ParaView под меню.
inline void drawParaViewToolbar(UiLayoutState& st) {
    const ThemePalette& p = themePalette(st.theme);
    const float ySep = ImGui::GetCursorScreenPos().y + 2.0f;
    auto sep = [&]() {
        ImGui::SameLine(0.0f, 5.0f);
        const float x = ImGui::GetCursorScreenPos().x;
        ImGui::GetWindowDrawList()->AddLine(ImVec2(x, ySep), ImVec2(x, ySep + 18.0f), toU32(p.borderStrong), 1.0f);
        ImGui::Dummy(ImVec2(2.0f, 22.0f));
        ImGui::SameLine(0.0f, 5.0f);
    };

    if (toolbarButton("tb_open", IconKind::Open, _TR("Open", "Открыть"), false, st.theme,
                      _TR("Open STL model (Ctrl+O)", "Открыть STL модель (Ctrl+O)"))) {
        std::string path = openFileDialog();
        if (!path.empty() && loadModel(path)) {
            aeroModelPath = path;
            recentfiles::add(path, recentfiles::defaultPath(), 6);
            caeSyncGeometry();
            applyCameraPreset(6);
        }
    }
    ImGui::SameLine(0.0f, 3.0f);
    if (toolbarButton("tb_shot", IconKind::Camera, nullptr, false, st.theme,
                      _TR("Screenshot (F5)", "Скриншот (F5)"))) {
        aeroScreenshotRequested = true;
    }

    sep();

    // Управление LBM
    const bool lbmOn = lbmParams.enabled;
    if (toolbarButton("tb_run", lbmOn ? IconKind::Pause : IconKind::Play,
                      lbmOn ? _TR("Pause", "Пауза") : _TR("Run", "Пуск"),
                      lbmOn, st.theme,
                      _TR("Toggle LBM solver", "Включить/остановить решатель LBM"))) {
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
    }
    ImGui::SameLine(0.0f, 3.0f);
    if (toolbarButton("tb_step", IconKind::Step, nullptr, false, st.theme,
                      _TR("Single LBM step", "Один шаг LBM"))) {
        if (!lbmInitialized) initLBM();
        if (lbmInitialized) stepLBMCPU(1);
    }
    ImGui::SameLine(0.0f, 3.0f);
    if (toolbarButton("tb_reset_lbm", IconKind::Reset, nullptr, false, st.theme,
                      _TR("Reset & reinitialize LBM", "Сбросить и переинициализировать LBM"))) {
        if (lbmInitialized) shutdownLBM();
        if (!g_vertices.empty()) lbmActivateWithPrecompute(8);
        computeStreamlines();
        updateVertexColors();
    }

    sep();

    // Пресеты камеры
    auto camBtn = [&](const char* lbl, int preset, const char* tip) {
        if (ImGui::SmallButton(lbl)) applyCameraPreset(preset);
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tip);
        ImGui::SameLine(0.0f, 2.0f);
    };
    camBtn("+X", 0, _TR("View +X", "Вид +X"));
    camBtn("-X", 1, _TR("View -X", "Вид -X"));
    camBtn("+Y", 2, _TR("Top +Y", "Сверху +Y"));
    camBtn("-Y", 3, _TR("Bottom -Y", "Снизу -Y"));
    camBtn("+Z", 4, _TR("Front +Z", "Спереди +Z"));
    camBtn("Iso", 5, _TR("Isometric", "Изометрия"));
    camBtn("Fit", 6, _TR("Zoom to model", "Вписать модель"));

    sep();

    // Быстрое переключение слоёв визуализации (как активное представление в ParaView)
    if (toolbarButton("tb_slice", IconKind::Slice, _TR("Slice", "Срез"), showSlicePlane, st.theme,
                      _TR("Toggle CFD slice plane (F4)", "Показать/скрыть срез поля (F4)"))) {
        showSlicePlane = !showSlicePlane;
        aeroShowSlice = showSlicePlane;
    }
    ImGui::SameLine(0.0f, 3.0f);
    if (toolbarButton("tb_stream", IconKind::Streamlines, _TR("Streams", "Линии"), showStreamlines, st.theme,
                      _TR("Toggle streamlines (F3)", "Показать/скрыть линии тока (F3)"))) {
        showStreamlines = !showStreamlines;
        if (showStreamlines) computeStreamlines();
    }
    ImGui::SameLine(0.0f, 3.0f);
    if (toolbarButton("tb_cp", IconKind::Forces, "Cp", showPressure, st.theme,
                      _TR("Toggle surface Cp pressure map (F2)", "Карта давления Cp на поверхности (F2)"))) {
        showPressure = !showPressure;
        updateVertexColors();
    }

    sep();

    // Split View (как Split Horizontal в ParaView)
    const char* splitLabels[3] = {
        _TR("Single", "Один вид"),
        _TR("Split: Plots", "Сплит: Графики"),
        _TR("Split: Table", "Сплит: Таблица")
    };
    if (toolbarButton("tb_split", IconKind::Split, splitLabels[st.centerSplit % 3],
                      st.centerSplit > 0, st.theme,
                      _TR("Split viewport with Convergence plots or SpreadSheet table",
                          "Разделить центр: 3D-вид + графики сходимости или таблица SpreadSheet"))) {
        st.centerSplit = (st.centerSplit + 1) % 3;
        uiCenterSplit = st.centerSplit;
    }
    ImGui::SameLine(0.0f, 3.0f);
    if (toolbarButton("tb_layout", IconKind::Spreadsheet,
                      st.layoutPreset == 0 ? "ParaView" : "3-Pane",
                      st.layoutPreset == 0, st.theme,
                      _TR("Switch layout: ParaView (Pipeline+Props left) / 3-Pane",
                          "Сменить компоновку: ParaView (Pipeline+Свойства слева) / 3 колонки"))) {
        st.layoutPreset = (st.layoutPreset == 0) ? 1 : 0;
        uiLayoutPreset = st.layoutPreset;
    }
    ImGui::SameLine(0.0f, 3.0f);
    if (toolbarButton("tb_theme", IconKind::Theme,
                      st.theme == ThemeParaViewLight ? _TR("Light", "Светлая") : _TR("Dark", "Тёмная"),
                      st.theme == ThemeParaViewLight, st.theme,
                      _TR("Toggle Graphite Dark / ParaView Light theme",
                          "Переключить тему: Graphite Dark / ParaView Light"))) {
        setThemeAndApply(st, st.theme == ThemeGraphiteDark ? ThemeParaViewLight : ThemeGraphiteDark, true);
    }

    // Принудительно завершаем линию, чтобы не падать на ImGui::SameLine перед End
    ImGui::NewLine();
}

// Pipeline Browser в стиле ParaView (источники и производные фильтры с глазками).
inline void drawPipelineBrowser(UiLayoutState& st) {
    char modelLabel[128];
    if (!g_vertices.empty()) {
        std::string shortName = aeroModelPath;
        const size_t slash = shortName.find_last_of("/\\");
        if (slash != std::string::npos) shortName = shortName.substr(slash + 1);
        if (shortName.empty()) shortName = _TR("Model", "Модель");
        std::snprintf(modelLabel, sizeof(modelLabel), "%s (%.3f m)", shortName.c_str(), maxDim);
    } else {
        std::snprintf(modelLabel, sizeof(modelLabel), "%s", _TR("No geometry loaded", "Нет геометрии"));
    }

    if (pipelineRow("pl_model", 0, IconKind::Open, modelLabel, uiSelectedLeaf == 15,
                    true, &showModel, st.theme, g_vertices.empty() ? 0 : 1)) {
        uiSelectedLeaf = 15;
    }

    char voxLabel[96];
    std::snprintf(voxLabel, sizeof(voxLabel), "%s (%dx%dx%d)",
                  _TR("Voxel / SDF", "Воксель / SDF"), g_voxNx, g_voxNy, g_voxNz);
    if (pipelineRow("pl_voxel", 1, IconKind::Mesh, voxLabel, uiSelectedLeaf == 14,
                    true, &showObstacle, st.theme, g_voxNx > 0 ? 1 : 0)) {
        uiSelectedLeaf = 14;
    }

    char lbmLabel[96];
    const char* modeName = (lbmParams.collisionMode == 2) ? "MRT+WALE"
                         : (lbmParams.collisionMode == 1) ? "TRT"
                         : (lbmParams.collisionMode == 3) ? "Reg" : "BGK";
    std::snprintf(lbmLabel, sizeof(lbmLabel), "LBM [%s] %dx%dx%d", modeName, lbmNx, lbmNy, lbmNz);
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
    if (pipelineRow("pl_slice", 2, IconKind::Slice, _TR("Field Slice (|V|/p)", "Срез поля (|V|/p)"),
                    uiSelectedLeaf == 25, true, &showSlicePlane, st.theme, 0)) {
        uiSelectedLeaf = 25;
    }
    if (showSlicePlane != prevSlice) aeroShowSlice = showSlicePlane;

    bool prevStreams = showStreamlines;
    char stLabel[64];
    std::snprintf(stLabel, sizeof(stLabel), "%s (%d)", _TR("Streamlines", "Линии тока"), numStreamlines);
    if (pipelineRow("pl_streams", 2, IconKind::Streamlines, stLabel, uiSelectedLeaf == 12,
                    true, &showStreamlines, st.theme, 0)) {
        uiSelectedLeaf = 12;
    }
    if (showStreamlines != prevStreams && showStreamlines) computeStreamlines();

    if (pipelineRow("pl_parts", 2, IconKind::Particles, _TR("Particle Streaklines", "Треки частиц"),
                    uiSelectedLeaf == 6, true, &aeroShowStreaklines, st.theme, 0)) {
        uiSelectedLeaf = 6;
    }

    bool vortexToggle = aeroShowVortices || aeroShowVortexTubes;
    if (pipelineRow("pl_vortex", 2, IconKind::Vortex, _TR("Vortices (Q / Tubes)", "Вихри (Q / трубки)"),
                    uiSelectedLeaf == 6, true, &vortexToggle, st.theme, 0)) {
        uiSelectedLeaf = 6;
    }
    if (vortexToggle != (aeroShowVortices || aeroShowVortexTubes)) {
        aeroShowVortices = vortexToggle;
        aeroShowVortexTubes = vortexToggle;
    }

    if (pipelineRow("pl_flow", 1, IconKind::Play, _TR("Flow & Boundary Conditions", "Поток и ГУ"),
                    uiSelectedLeaf == 9, false, nullptr, st.theme, 0)) {
        uiSelectedLeaf = 9;
    }
}

// Снэпшот ключевых параметров для индикации кнопки Apply в Properties (как в ParaView).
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

// Заголовочная панель Properties в стиле ParaView: кнопки Apply / Reset / Help.
inline void drawPropertiesActionBar(int workspace, int themeId) {
    PropertiesSnapshot& snap = propertiesSnapshot();
    const ThemePalette& p = themePalette(themeId);
    const bool isDirty = snap.dirty();

    if (isDirty) {
        ImGui::PushStyleColor(ImGuiCol_Button, p.applyReady);
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, p.applyHover);
        ImGui::PushStyleColor(ImGuiCol_Text, p.textOnAccent);
    }
    if (ImGui::Button(_TR("Apply", "Применить"), ImVec2(92.0f, 0.0f))) {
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
        ImGui::SetTooltip("%s", _TR("Apply modified solver, flow or display parameters (re-syncs LBM & streamlines)",
                                    "Применить параметры потока/LBM/линий тока (переинициализирует расчёт при изменении сетки или ГУ)"));
    }

    ImGui::SameLine(0.0f, 4.0f);
    if (ImGui::Button(_TR("Reset", "Сбросить"), ImVec2(76.0f, 0.0f))) {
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
    ImGui::SameLine(0.0f, 6.0f);
    if (isDirty) {
        ImGui::TextColored(p.warnCol, "%s", _TR("Modified", "Изменено"));
    } else {
        ImGui::TextDisabled("%s", _TR("Synced", "Применено"));
    }
    ImGui::Separator();
}

// Вторичный вид в центре при Split View (3D | Сходимость или 3D | SpreadSheet).
inline void drawSecondaryCenterView(UiLayoutState& st) {
    const ThemePalette& p = themePalette(st.theme);
    const int n = timelapseFrameCount();
    if (st.centerSplit == 1) {
        // --- Режим Графики сходимости (LBM + Силы) ---
        ImGui::TextColored(p.textMuted, "%s (%d %s)",
                           _TR("Live Convergence & Forces", "Мониторинг сходимости и сил"),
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
        const float ch = std::max(54.0f, (ImGui::GetContentRegionAvail().y - 108.0f) / 4.0f);
        drawEngineeringPlot(_TR("|Drag|", "|Сопр.|"), vDrag.data(), (int)vDrag.size(),
                            IM_COL32(235, 110, 95, 255), ch, st.theme, "N");
        drawEngineeringPlot(_TR("Lift Y", "Подъёмная Y"), vLift.data(), (int)vLift.size(),
                            IM_COL32(235, 185, 80, 255), ch, st.theme, "N");
        drawEngineeringPlot(_TR("Residual RMS", "Остаток RMS"), vRes.data(), (int)vRes.size(),
                            IM_COL32(105, 175, 245, 255), ch, st.theme, "");
        drawEngineeringPlot(_TR("Max |V|", "Макс. |V|"), vVmax.data(), (int)vVmax.size(),
                            IM_COL32(95, 200, 125, 255), ch, st.theme, "m/s");
    } else {
        // --- Режим SpreadSheet View (как в ParaView) ---
        ImGui::TextColored(p.textMuted, "%s",
                           _TR("SpreadSheet View — LBM & Forces Telemetry",
                               "SpreadSheet View — таблица величин LBM и сил"));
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

// Оверлеи 3D-вьюпорта в стиле ParaView: XYZ-ориентатор (левый низ) и Colorbar (правый низ).
inline void drawViewportOverlays(const UiRect& vp, int themeId) {
    if (!vp.valid() || vp.w < 140.0f || vp.h < 140.0f) return;
    ImDrawList* dl = ImGui::GetBackgroundDrawList();

    // 1) Угловой 3D XYZ-ориентатор (Orientation Axes)
    if (showAxes) {
        const ImVec2 gizmoPos(vp.x + 44.0f, vp.y + vp.h - 44.0f);
        drawOrientationGizmo(dl, gizmoPos, 26.0f, yaw, pitch, themeId);
    }

    // 2) Инженерный Colorbar
    if (showColorLegend && !g_vertices.empty() && vp.w > 260.0f && vp.h > 260.0f &&
        (showSlicePlane || showStreamlines || showPressure)) {
        const ThemePalette& p = themePalette(themeId);
        const float barW = 16.0f, barH = 164.0f;
        const float x0 = vp.x + vp.w - 92.0f;
        const float y0 = vp.y + vp.h - barH - 26.0f;
        const ImVec2 box0(x0 - 10.0f, y0 - 26.0f);
        const ImVec2 box1(x0 + barW + 66.0f, y0 + barH + 14.0f);
        dl->AddRectFilled(box0, box1, toU32(p.overlayBg), 3.0f);
        dl->AddRect(box0, box1, toU32(p.overlayBorder), 3.0f);

        const char* title = showPressure && !showSlicePlane && !showStreamlines
                            ? "Cp" : _TR("|V| (m/s)", "|V| (м/с)");
        dl->AddText(ImVec2(x0 - 4.0f, y0 - 20.0f), toU32(p.textPrimary), title);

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
            dl->AddText(ImVec2(x0 + barW + 7.0f, ty), toU32(p.textPrimary), lbl);
        }
    }
}

} // namespace aeroui

#endif // AEROS_WORKBENCH_H
