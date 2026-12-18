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
#include "thermal_lbm.h"
#include "settings_store.h"
#include "version.h"
#include "debug_log.h"
#include "timelapse.h"
#include "vulkan_renderer.h"
#include "stl_loader.h"
#include "model.h"
#include "streamlines.h"
#include "voxel_grid.h"
#include "mem_budget.h"
#include "atmosphere.h"
#include "test_mode.h"
#include "lbm.h"
#include "phys_sim.h"
#include "forces.h"
#include "flow_field.h"
#include "ui.h"
#include "lang.h"
#include "cae_ui.h"
#include "aero_ui_theme.h"
#include "naca_airfoil.h"
#include "mesh_doctor.h"
#include "aero_probe.h"
#include "aero_ui_widgets.h"
#include "aero_workbench.h"
#include "start_screen.h"
#include "recent_files.h"
#include "drop_files.h"
#include "fsr.h"
#include "framegen.h"
#include "interesting.h"
#include "lite_config.h"
#include "camera_benchmark.h"
#include "aeros_ui/aeros_ui_lua.h"
#include "vtk_export.h"
#include "aero_polar.h"
#include "ui/ui_internal.h"

namespace aeros_ui_int {

void drawModelVizPanels(const aeroui::ThemePalette& pal, float uiFontScale) {
(void)pal;
(void)uiFontScale;
if (uiSelectedLeaf == 12 && ImGui::CollapsingHeader(_TR("Streamlines", "Линии тока"), ImGuiTreeNodeFlags_DefaultOpen)) {
    ImGui::Checkbox(_TR("Show Streamlines", "Показывать линии тока"), &showStreamlines);
    ImGui::SliderInt(_TR("Count##sl", "Количество##sl"), &numStreamlines, 4, 500);
    ImGui::SliderInt(_TR("Steps", "Шагов"), &streamlineSteps, 20, 1500);
    ImGui::SliderFloat(_TR("Step Size", "Шаг"), &streamlineStepSize, 0.01f, 0.5f);
    ImGui::SliderFloat(_TR("Line Width", "Толщина линии"), &streamlineWidth, 1.0f, 5.0f);
    ImGui::SliderFloat(_TR("Alpha", "Прозрачность"), &streamlineAlpha, 0.1f, 1.0f);
    ImGui::Checkbox(_TR("Color by Velocity", "Окраска по скорости"), &aeroColorStreamlinesByVelocity);
    ImGui::Checkbox(_TR("Surface Seeding", "Старт с поверхности"), &aeroSurfaceStreamlines);
    if (ImGui::Button(_TR("Rebuild Streamlines", "Перестроить линии тока"))) computeStreamlines();
    ImGui::SameLine(); if (ImGui::Button("16")) { numStreamlines=16; computeStreamlines(); }
    ImGui::SameLine(); if (ImGui::Button("48")) { numStreamlines=48; computeStreamlines(); }
    ImGui::SameLine(); if (ImGui::Button("120")) { numStreamlines=120; computeStreamlines(); }
    ImGui::SameLine(); if (ImGui::Button("250")) { numStreamlines=250; computeStreamlines(); }
}

if (uiSelectedLeaf == 25 && ImGui::CollapsingHeader(_TR("Field Slice (|V| / p / Vorticity)", "Срез поля (|V| / p / завихренность)"), ImGuiTreeNodeFlags_DefaultOpen)) {
    if (ImGui::Checkbox(_TR("Show Field Slice", "Показывать срез поля"), &showSlicePlane)) {
        aeroShowSlice = showSlicePlane;
    }
    ImGui::SameLine();
    ImGui::Checkbox(_TR("Outline", "Рамка"), &aeroSliceShowOutline);

    {
        const char* visNames[] = {
            _TR("Pressure (Cp)", "Давление (Cp)"),
            _TR("Velocity |V|", "Скорость |V|"),
            _TR("Vorticity |w|", "Завихренность |w|"),
            _TR("Q-Criterion", "Q-критерий"),
            _TR("Turbulent KE", "Турб. энергия TKE"),
            _TR("Mach Number", "Число Маха"),
            _TR("Helicity", "Спиральность"),
            _TR("Total Pressure", "Полное давление")
        };
        int vm = (int)aeroVisMode;
        if (vm < 0 || vm > 7) vm = 1;
        if (ImGui::Combo(_TR("Scalar Field", "Поле"), &vm, visNames, 8)) {
            aeroVisMode = (AeroVisMode)vm;
            updateVertexColors();
        }
    }
    {
        const char* cmapNames[] = {
            _TR("Rainbow / Jet", "Инженерная (Rainbow)"),
            "Viridis",
            "Turbo",
            "Coolwarm"
        };
        if (ImGui::Combo(_TR("Color Map", "Палитра"), &aeroColorMap, cmapNames, 4)) {
            updateVertexColors();
            computeStreamlines();
        }
    }
    ImGui::Separator();
    {
        const char* axisNames[] = {"X", "Y", "Z"};
        ImGui::Combo(_TR("Slice Axis", "Ось среза"), &aeroSliceAxis, axisNames, 3);
    }
    ImGui::SliderFloat(_TR("Slice Position", "Позиция среза"), &aeroSlicePos, -0.5f, 1.5f, "%.2f");

    ImGui::Separator();
    ImGui::TextUnformatted(_TR("Field Extent & Wake", "Размер поля и след"));
    ImGui::SliderFloat(_TR("Size Scale", "Масштаб размера"), &aeroSliceSizeScale, 0.5f, 6.0f, "%.2fx");
    if (ImGui::SmallButton("1.0x")) aeroSliceSizeScale = 1.0f;
    ImGui::SameLine(); if (ImGui::SmallButton("1.5x")) aeroSliceSizeScale = 1.5f;
    ImGui::SameLine(); if (ImGui::SmallButton("2.5x")) aeroSliceSizeScale = 2.5f;
    ImGui::SameLine(); if (ImGui::SmallButton("4.0x")) aeroSliceSizeScale = 4.0f;
    ImGui::SameLine(); if (ImGui::SmallButton("6.0x")) aeroSliceSizeScale = 6.0f;

    ImGui::SliderFloat(_TR("Wake Extension", "Удлинение следа"), &aeroSliceExtendBehind, 0.0f, 5.0f, "%.2f L");
    ImGui::SliderFloat(_TR("Offset U", "Смещение U"), &aeroSliceOffsetU, -3.0f, 3.0f, "%.2f L");
    ImGui::SliderFloat(_TR("Offset V", "Смещение V"), &aeroSliceOffsetV, -3.0f, 3.0f, "%.2f L");
    ImGui::SliderInt(_TR("Grid Resolution", "Детализация сетки"), &aeroSliceResolution, 24, 192);
    ImGui::SliderFloat(_TR("Slice Alpha", "Прозрачность"), &aeroSliceAlpha, 0.1f, 1.0f, "%.2f");
    ImGui::Checkbox(_TR("GPU 3D Slice Shader", "GPU-шейдер 3D-среза"), &aeroSliceGpuShader);
    ImGui::SameLine();
    ImGui::Checkbox(_TR("Slice LIC", "LIC на срезе"), &aeroSliceLIC);

    ImGui::Separator();
    ImGui::TextUnformatted(_TR("Color Range (|V|)", "Диапазон шкалы (|V|)"));
    ImGui::Checkbox(_TR("Auto Range", "Автодиапазон"), &aeroSliceAutoRange);
    if (aeroSliceAutoRange) {
        float effMin = 0.0f, effMax = 10.0f;
        aeroEffectiveSpeedRange(effMin, effMax);
        ImGui::TextDisabled("%.2f .. %.2f %s", effMin, effMax, _TR("m/s", "м/с"));
    } else {
        if (ImGui::SliderFloat(_TR("V min (m/s)", "V мин (м/с)"), &aeroSliceVMin, 0.0f, 200.0f, "%.2f")) {
            if (aeroSliceVMin > aeroSliceVMax - 0.1f) aeroSliceVMax = aeroSliceVMin + 0.1f;
        }
        if (ImGui::SliderFloat(_TR("V max (m/s)", "V макс (м/с)"), &aeroSliceVMax, 0.1f, 500.0f, "%.2f")) {
            if (aeroSliceVMax < aeroSliceVMin + 0.1f) aeroSliceVMin = aeroSliceVMax - 0.1f;
        }
    }

    ImGui::Separator();
    ImGui::TextUnformatted(_TR("LBM Fluid Domain", "Расчётный домен LBM"));
    ImGui::SliderFloat(_TR("Domain Padding", "Размер домена LBM"), &lbmParams.domainPadding, 0.05f, 3.0f, "%.2f");
    if (ImGui::Button(_TR("Reinit LBM with New Domain", "Перезапустить LBM с новым доменом"))) {
        if (lbmParams.enabled && !g_vertices.empty()) {
            shutdownLBM();
            lbmActivateWithPrecompute(8);
            computeStreamlines();
        }
    }
    ImGui::SameLine();
    if (ImGui::Button(_TR("Reset Slice", "Сбросить срез"))) {
        aeroSlicePos = 0.5f;
        aeroSliceSizeScale = 1.5f;
        aeroSliceExtendBehind = 0.5f;
        aeroSliceOffsetU = 0.0f;
        aeroSliceOffsetV = 0.0f;
        aeroSliceResolution = 128;
        aeroSliceAlpha = 0.78f;
        aeroSliceAutoRange = true;
    }

    ImGui::Separator();
    ImGui::TextUnformatted(_TR("Plot Over Line (CFD Profile)", "Профиль по линии (Plot-Over-Line)"));
    static glm::vec3 s_lineP0(-1.0f, 0.0f, 0.0f);
    static glm::vec3 s_lineP1(1.0f, 0.0f, 0.0f);
    static bool s_lineInit = false;
    static int s_lineCount = 64;
    static std::vector<CfdLineSample> s_lineSamples;
    static std::string s_lineExportMsg;
    if (!s_lineInit && maxDim > 0.01f) {
        s_lineP0 = center + glm::vec3(-maxDim * 0.9f, 0.0f, 0.0f);
        s_lineP1 = center + glm::vec3( maxDim * 1.2f, 0.0f, 0.0f);
        s_lineInit = true;
    }
    ImGui::DragFloat3(_TR("Line Start P0", "Начало линии P0"), &s_lineP0.x, 0.05f);
    ImGui::DragFloat3(_TR("Line End P1", "Конец линии P1"), &s_lineP1.x, 0.05f);
    ImGui::SliderInt(_TR("Line Samples", "Точек на линии"), &s_lineCount, 8, 256);
    if (ImGui::Button(_TR("Sample Line", "Снять профиль"))) {
        s_lineSamples = sampleCfdLine(s_lineP0, s_lineP1, s_lineCount);
        s_lineExportMsg.clear();
    }
    ImGui::SameLine();
    if (ImGui::Button(_TR("Fit Along Flow", "По потоку"))) {
        s_lineP0 = center + glm::vec3(-maxDim * 1.0f, 0.0f, 0.0f);
        s_lineP1 = center + glm::vec3( maxDim * 1.5f, 0.0f, 0.0f);
        s_lineSamples = sampleCfdLine(s_lineP0, s_lineP1, s_lineCount);
        s_lineExportMsg.clear();
    }
    ImGui::SameLine();
    if (ImGui::Button(_TR("Export Line CSV", "Экспорт CSV линии")) && !s_lineSamples.empty()) {
        if (exportCfdLineCSV("aeros_line_profile.csv", s_lineSamples)) {
            s_lineExportMsg = "aeros_line_profile.csv";
        }
    }
    if (!s_lineExportMsg.empty()) {
        ImGui::TextDisabled("%s: %s", _TR("Saved", "Сохранено"), s_lineExportMsg.c_str());
    }
    if (!s_lineSamples.empty()) {
        std::vector<float> uVals(s_lineSamples.size()), pVals(s_lineSamples.size());
        float uMax = 0.0f, pMin = s_lineSamples[0].p, pMax = s_lineSamples[0].p;
        for (size_t i = 0; i < s_lineSamples.size(); ++i) {
            uVals[i] = s_lineSamples[i].uMag;
            pVals[i] = s_lineSamples[i].p;
            if (uVals[i] > uMax) uMax = uVals[i];
            if (pVals[i] < pMin) pMin = pVals[i];
            if (pVals[i] > pMax) pMax = pVals[i];
        }
        ImGui::PlotLines(_TR("|V| (m/s)", "|V| (м/с)"), uVals.data(), (int)uVals.size(),
                         0, nullptr, 0.0f, std::max(0.1f, uMax * 1.05f), ImVec2(0, 64));
        ImGui::PlotLines(_TR("Pressure (Pa)", "Давление (Па)"), pVals.data(), (int)pVals.size(),
                         0, nullptr, pMin - 0.1f, pMax + 0.1f, ImVec2(0, 64));
    }
}

if (uiSelectedLeaf == 13 && ImGui::CollapsingHeader(_TR("Pressure & Forces", "Давление и силы"), ImGuiTreeNodeFlags_DefaultOpen)) {
    ImGui::Checkbox(_TR("Show Pressure Colors", "Показывать давление"), &showPressure);
    ImGui::Checkbox(_TR("Show Lift/Drag Vectors", "Показывать векторы Под/Сопр"), &showLiftDrag);
    ImGui::Checkbox(_TR("Show Color Legend", "Показывать легенду"), &showColorLegend);
    float q = 0.5f * airDensity * flowSpeed * flowSpeed;
    float Cd = 0, Cl = 0;
    if (q > 1e-6f && aeroRefArea > 1e-6f) {
        Cd = dragMagnitude / (q * aeroRefArea);
        Cl = liftMagnitude / (q * aeroRefArea);
    }
    ImGui::Text("%s:  %.3f N | Cd: %.4f", _TR("Drag", "Сопротивление"), dragMagnitude, Cd);
    ImGui::Text("%s:  %.3f N | Cl: %.4f | L/D: %.2f", _TR("Lift", "Подъемная сила"), liftMagnitude, Cl, liftToDragRatio);
    ImGui::Text("%s: %.3f Nm | CoP: (%.2f, %.2f, %.2f)", _TR("Moment", "Момент"), momentMagnitude, centerOfPressure.x, centerOfPressure.y, centerOfPressure.z);
    ImGui::Text("%s: %.4f m2 | q: %.1f Pa | Re: %.0f", _TR("Ref Area", "Площадь"), aeroRefArea, q, aeroReNumber);
    if (lbmInitialized) {
        ImGui::Text("LBM %s: [%.2f, %.2f] | TKE avg %.4f", _TR("Pressure", "Давление"),
                    lbmPressureMin, lbmPressureMax, lbmTKE);
    }
    ImGui::Separator();
    // v1.46.0 — A/B сравнение прогонов (Run A vs Run B)
    struct AeroRunSnapshot {
        bool valid = false;
        char label[64] = "";
        float cd = 0.0f, cl = 0.0f, ld = 0.0f, re = 0.0f, speed = 0.0f, dragN = 0.0f, liftN = 0.0f;
    };
    static AeroRunSnapshot s_runA, s_runB;
    if (ImGui::Button(_TR("Save Run A", "Снимок A"))) {
        s_runA.valid = true;
        std::snprintf(s_runA.label, sizeof(s_runA.label), "V=%.1f (%s)", flowSpeed, lbmInitialized ? "LBM" : "Aero");
        s_runA.cd = Cd; s_runA.cl = Cl; s_runA.ld = liftToDragRatio;
        s_runA.re = aeroReNumber; s_runA.speed = flowSpeed;
        s_runA.dragN = dragMagnitude; s_runA.liftN = liftMagnitude;
        debugLogAction("A/B", "сохранён снимок A: Cd=%.4f Cl=%.4f", Cd, Cl);
    }
    ImGui::SameLine();
    if (ImGui::Button(_TR("Save Run B", "Снимок B"))) {
        s_runB.valid = true;
        std::snprintf(s_runB.label, sizeof(s_runB.label), "V=%.1f (%s)", flowSpeed, lbmInitialized ? "LBM" : "Aero");
        s_runB.cd = Cd; s_runB.cl = Cl; s_runB.ld = liftToDragRatio;
        s_runB.re = aeroReNumber; s_runB.speed = flowSpeed;
        s_runB.dragN = dragMagnitude; s_runB.liftN = liftMagnitude;
        debugLogAction("A/B", "сохранён снимок B: Cd=%.4f Cl=%.4f", Cd, Cl);
    }
    if (s_runA.valid || s_runB.valid) {
        ImGui::SameLine();
        if (ImGui::Button(_TR("Clear A/B", "Сброс A/B"))) { s_runA.valid = false; s_runB.valid = false; }
        if (ImGui::BeginTable("##abCompare", 4, ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg)) {
            ImGui::TableSetupColumn(_TR("Metric", "Параметр"));
            ImGui::TableSetupColumn("A");
            ImGui::TableSetupColumn("B");
            ImGui::TableSetupColumn("B - A");
            ImGui::TableHeadersRow();
            auto abRow = [&](const char* name, float a, float b, bool va, bool vb) {
                ImGui::TableNextRow();
                ImGui::TableSetColumnIndex(0); ImGui::TextUnformatted(name);
                ImGui::TableSetColumnIndex(1); if (va) ImGui::Text("%.4f", a); else ImGui::TextDisabled("-");
                ImGui::TableSetColumnIndex(2); if (vb) ImGui::Text("%.4f", b); else ImGui::TextDisabled("-");
                ImGui::TableSetColumnIndex(3);
                if (va && vb) {
                    const float d = b - a;
                    const float pct = (std::fabs(a) > 1e-6f) ? (d / std::fabs(a) * 100.0f) : 0.0f;
                    ImGui::Text("%+.4f (%+.1f%%)", d, pct);
                } else ImGui::TextDisabled("-");
            };
            abRow("Cd", s_runA.cd, s_runB.cd, s_runA.valid, s_runB.valid);
            abRow("Cl", s_runA.cl, s_runB.cl, s_runA.valid, s_runB.valid);
            abRow("L/D", s_runA.ld, s_runB.ld, s_runA.valid, s_runB.valid);
            abRow("Drag (N)", s_runA.dragN, s_runB.dragN, s_runA.valid, s_runB.valid);
            abRow("Lift (N)", s_runA.liftN, s_runB.liftN, s_runA.valid, s_runB.valid);
            ImGui::EndTable();
        }
    }
    ImGui::Separator();
    if (ImGui::Button(_TR("Export Forces CSV (F6)", "Экспорт сил в CSV (F6)"))) {
        aeroCSVExportRequested = true;
        debugLogAction("кнопка", "экспорт сил в CSV (панель LBM)");
    }
    if (ImGui::Button(_TR("Screenshot BMP (F5)", "Скриншот BMP (F5)"))) {
        aeroScreenshotRequested = true;
        debugLogAction("кнопка", "скриншот BMP (панель LBM)");
    }
    if (!aeroLastCSVPath.empty()) ImGui::Text("CSV: %s", aeroLastCSVPath.c_str());
    if (!aeroLastScreenshotPath.empty()) ImGui::Text("BMP: %s", aeroLastScreenshotPath.c_str());
    if (showColorLegend && showPressure) {
        ImGui::Separator();
        ImGui::Text("%s:", _TR("Color Legend", "Легенда цветов"));
        if (aeroVisMode == AeroVisMode::Pressure) {
            // v1.26.0 — настоящая цветовая шкала вместо текстовой.
            // Старая надпись обещала «Cp: -3.0 (синий) -> 0 (жёлтый) -> +1.0 (красный)»,
            // но окно раскраски было фиксированным и не совпадало с данными: ноль
            // попадал на 75% шкалы и рисовался оранжевым. Теперь показываем ровно
            // те цвета и тот диапазон, которые реально применяются к модели.
            float lo = aeroCpAutoRange ? g_cpLo : aeroCpMin;
            float hi = aeroCpAutoRange ? g_cpHi : aeroCpMax;
            if (!(hi - lo > 1e-4f)) { lo = -2.0f; hi = 2.0f; }
            ImVec2 barPos = ImGui::GetCursorScreenPos();
            float barW = ImGui::GetContentRegionAvail().x;
            if (barW < 80.0f) barW = 220.0f;
            const float barH = 14.0f;
            ImDrawList* dl = ImGui::GetWindowDrawList();
            const int SEG = 96;
            for (int k = 0; k < SEG; ++k) {
                float t0 = (float)k / (float)SEG;
                float t1 = (float)(k + 1) / (float)SEG;
                float cp = lo + (hi - lo) * (t0 + t1) * 0.5f;
                glm::vec3 c = pressureColorInRange(cp, lo, hi);
                dl->AddRectFilled(ImVec2(barPos.x + barW * t0, barPos.y),
                                  ImVec2(barPos.x + barW * t1 + 0.6f, barPos.y + barH),
                                  IM_COL32((int)(c.x * 255.0f), (int)(c.y * 255.0f), (int)(c.z * 255.0f), 255));
            }
            dl->AddRect(barPos, ImVec2(barPos.x + barW, barPos.y + barH), ImGui::GetColorU32(ImGuiCol_Border));
            if (lo < 0.0f && hi > 0.0f) {
                float zx = barPos.x + barW * (0.0f - lo) / (hi - lo);
                dl->AddLine(ImVec2(zx, barPos.y - 2.0f), ImVec2(zx, barPos.y + barH + 2.0f),
                            ImGui::GetColorU32(ImGuiCol_Text), 1.4f);
            }
            ImGui::Dummy(ImVec2(barW, barH));
            ImGui::Text("Cp: %.2f (%s)   0 (%s)   +%.2f (%s)", lo, _TR("suction", "разрежение"),
                        _TR("freestream", "поток"), hi, _TR("stagnation", "торможение"));
            if (ImGui::Checkbox(_TR("Auto Cp range", "Авто-диапазон Cp"), &aeroCpAutoRange)) {
                debugLogAction("карта давления", "авто-диапазон Cp %s",
                               aeroCpAutoRange ? "включён" : "выключен");
            }
            if (aeroCpAutoRange) {
                ImGui::Text("%s: [%.2f; %.2f]  (%s: [%.1f; %.1f] Па)",
                            _TR("Range from data", "Диапазон по данным"), g_cpLo, g_cpHi,
                            _TR("LBM pressure", "Давление LBM"), lbmPressureMin, lbmPressureMax);
            } else {
                if (ImGui::SliderFloat(_TR("Cp min", "Cp минимум"), &aeroCpMin, -4.0f, -0.05f)) {
                    if (aeroCpMin > aeroCpMax - 0.05f) aeroCpMin = aeroCpMax - 0.05f;
                    if (showPressure) updateVertexColors();
                }
                if (ImGui::SliderFloat(_TR("Cp max", "Cp максимум"), &aeroCpMax, 0.05f, 4.0f)) {
                    if (aeroCpMax < aeroCpMin + 0.05f) aeroCpMax = aeroCpMin + 0.05f;
                    if (showPressure) updateVertexColors();
                }
            }
        }
        else if (aeroVisMode == AeroVisMode::VelocityMagnitude) ImGui::Text("|U|: 0 (blue, %s) -> %.1f m/s (red, %s)", _TR("low", "мало"), maxSpeedForColor, _TR("high", "много"));
        else if (aeroVisMode == AeroVisMode::Vorticity) ImGui::Text("|w|: 0 (blue) -> 10 (white) -> 20+ (red)");
        else if (aeroVisMode == AeroVisMode::QCriterion) ImGui::Text("Q: <0 (blue, strain) | >0 (red/yellow, vortex)");
        else if (aeroVisMode == AeroVisMode::TurbulentKE) ImGui::Text("TKE: 0 (dark) -> high (purple/yellow)");
        else if (aeroVisMode == AeroVisMode::MachNumber) ImGui::Text("Mach: 0 (blue) -> 0.8 (yellow) -> 1.5+ (red, supersonic)");
        else if (aeroVisMode == AeroVisMode::Helicity) ImGui::Text("%s: -1 (blue) -> 0 (white) -> +1 (red)", _TR("Helicity", "Спиральность"));
        else if (aeroVisMode == AeroVisMode::TotalPressure) ImGui::Text("Pt: low (blue, loss) -> high (red, freestream)");
    }
}

if (uiSelectedLeaf == 14 && ImGui::CollapsingHeader(_TR("Voxel Grid & Collision", "Воксельная сетка и коллизия"), ImGuiTreeNodeFlags_DefaultOpen)) {
    ImGui::Checkbox(_TR("Enable Voxel Collision", "Включить воксельную коллизию"), &useVoxelCollision);
    ImGui::SliderInt(_TR("Voxel Resolution", "Разрешение вокселей"), &voxelResolution, 16, 128);
    if (!g_vertices.empty()) {
        const glm::vec3 modelSize = maxBB - minBB;
        const int presets[3] = {24, 48, 96};
        const char* labelRu[3] = {"Грубо (24)", "Средне (48)", "Точно (96)"};
        const char* labelEn[3] = {"Coarse (24)", "Medium (48)", "Fine (96)"};
        for (int i = 0; i < 3; ++i) {
            if (i) ImGui::SameLine();
            if (ImGui::SmallButton(currentLanguage == Language::Russian ? labelRu[i] : labelEn[i])) {
                voxelResolution = presets[i];
                if (reloadActiveModel()) caeSyncGeometry();
            }
        }
        const VoxelPlan plan = voxelPlan(modelSize, voxelResolution, membudget::budgetBytes());
        const double estSec = voxelizeEstimateMs(modelVertexCount / 3, plan.cells) / 1000.0;
        ImGui::TextDisabled(_TR("Plan: %dx%dx%d  ·  ~%s RAM  ·  ~%.2f s",
                                "План: %dx%dx%d  ·  ~%s ОЗУ  ·  ~%.2f с"),
                            plan.nx, plan.ny, plan.nz,
                            membudget::formatBytes(plan.bytes).c_str(), estSec);
        if (g_voxelLastMs > 0.0)
            ImGui::TextDisabled(_TR("Last voxelization: %.0f ms", "Последняя вокселизация: %.0f мс"), g_voxelLastMs);
    }
    if (ImGui::Button(_TR("Rebuild Voxel Grid", "Перестроить воксели"))) {
        buildVoxelGrid(g_vertices, voxelResolution);
        if (lbmParams.enabled) { shutdownLBM(); initLBM(); }
    }
    ImGui::Text("%s: %dx%dx%d (%lld %s) | %.1f ms",
                _TR("Grid", "Сетка"), g_voxNx, g_voxNy, g_voxNz, g_voxelSolidCells,
                _TR("solid", "твёрдых"), perfVoxelMs);
    if (lbmInitialized)
        ImGui::TextDisabled("%s: %dx%dx%d", _TR("Solver domain", "Домен расчёта"), lbmNx, lbmNy, lbmNz);
}

if (uiSelectedLeaf == 15 && ImGui::CollapsingHeader(_TR("Model & Display", "Модель и отображение"), ImGuiTreeNodeFlags_DefaultOpen)) {
    if (!g_vertices.empty()) {
        static const char* kUnitNamesRu[] = {"мм", "см", "м"};
        static const char* kUnitNamesEn[] = {"mm", "cm", "m"};
        const char* const* unitNames = (currentLanguage == Language::Russian) ? kUnitNamesRu : kUnitNamesEn;
        int units = aeroModelUnits;
        ImGui::SetNextItemWidth(120.0f * uiFontScale);
        if (ImGui::Combo(_TR("Model units", "Единицы модели"), &units, unitNames, 3)) {
            if (units != aeroModelUnits) {
                aeroModelUnits = units;
                debugLogAction("модель", "единицы модели: %s", unitNames[units]);
                if (dropfiles::classify(aeroModelPath) == dropfiles::Kind::Model) {
                    if (loadModel(aeroModelPath)) caeSyncGeometry();
                }
            }
        }
        const glm::vec3 modelSize = maxBB - minBB;
        ImGui::TextDisabled(_TR("Bounds: %.3f × %.3f × %.3f m (%d verts)",
                                "Габариты: %.3f × %.3f × %.3f м (%d вершин)"),
                            modelSize.x, modelSize.y, modelSize.z, modelVertexCount);
        ImGui::Separator();
    }
    ImGui::Checkbox(_TR("Show Model", "Показывать модель"), &showModel);
    ImGui::Checkbox(_TR("Show Obstacle", "Показывать препятствие"), &showObstacle);
    if (showObstacle) {
        ImGui::SliderFloat(_TR("Obstacle Alpha", "Прозрачность препятствия"), &obstacleAlpha, 0.02f, 1.0f, "%.2f");
        ImGui::ColorEdit3(_TR("Obstacle Color", "Цвет препятствия"), &obstacleColor[0]);
    }
    ImGui::Checkbox(_TR("Show Bounding Box", "Показывать рамку"), &showBoundingBox);
    ImGui::Checkbox(_TR("Show Axes", "Показывать оси"), &showAxes);
    ImGui::Checkbox(_TR("Lighting", "Освещение"), &lightingEnabled);
    ImGui::Checkbox("VSync", &vsyncEnabled);
    ImGui::Checkbox(_TR("Limit FPS", "Ограничить FPS"), &limitFPS);
    if (limitFPS) ImGui::SliderFloat(_TR("Max FPS", "Макс. FPS"), &maxFPS, 10.0f, 240.0f);
    ImGui::SliderFloat(_TR("Camera Speed", "Скорость камеры"), &cameraSpeedMultiplier,
                       0.02f, 10.0f, "%.2fx", ImGuiSliderFlags_Logarithmic);
    {
        const float effSpeed = 1.8f * ((std::isfinite(maxDim) && maxDim > 0.05f) ? std::min(maxDim, 50.0f) : 1.0f) * cameraSpeedMultiplier;
        ImGui::SameLine();
        ImGui::TextDisabled("(%.2f %s) [ / ]", effSpeed, _TR("m/s", "м/с"));
        const float presets[] = {0.1f, 0.25f, 0.5f, 1.0f, 2.0f, 5.0f};
        const char* pLabels[] = {"0.1x", "0.25x", "0.5x", "1x", "2x", "5x"};
        for (int pi = 0; pi < 6; ++pi) {
            if (pi > 0) ImGui::SameLine();
            if (ImGui::SmallButton(pLabels[pi])) cameraSpeedMultiplier = presets[pi];
        }
    }
    ImGui::SliderFloat(_TR("Mouse Sens", "Чувств. мыши"), &mouseSensitivity, 0.05f, 1.0f);
    ImGui::ColorEdit3(_TR("Background", "Фон"), &bgColor[0]);
    ImGui::ColorEdit3(_TR("Model Color", "Цвет модели"), &modelColor[0]);
    ImGui::Checkbox(_TR("Save Settings on Exit", "Сохранять настройки при выходе"), &aeroSaveSettings);
    ImGui::Separator();
    ImGui::TextUnformatted(_TR("Model Transform & Ground", "Трансформация модели и земля"));
    static glm::vec3 s_trShift(0.0f);
    static glm::vec3 s_trRotDeg(0.0f);
    static float s_trScale = 1.0f;
    static bool s_trGround = true;
    ImGui::DragFloat3(_TR("Translate (m)", "Сдвиг (м)"), &s_trShift.x, 0.05f);
    ImGui::DragFloat3(_TR("Rotate (deg)", "Поворот (град)"), &s_trRotDeg.x, 1.0f, -180.0f, 180.0f);
    ImGui::DragFloat(_TR("Scale", "Масштаб"), &s_trScale, 0.02f, 0.01f, 100.0f, "%.3f");
    ImGui::Checkbox(_TR("Place on Ground (minY = 0)", "Поставить на землю (minY = 0)"), &s_trGround);
    if (ImGui::Button(_TR("Apply Transform", "Применить трансформацию"))) {
        if (transformActiveModel(s_trShift, s_trRotDeg, s_trScale, s_trGround)) {
            s_trShift = glm::vec3(0.0f);
            s_trRotDeg = glm::vec3(0.0f);
            s_trScale = 1.0f;
            caeSyncGeometry();
            debugLogAction("модель", "трансформация применена");
        }
    }
    ImGui::SameLine();
    if (ImGui::Button(_TR("Drop to Ground", "Опустить на землю"))) {
        if (transformActiveModel(glm::vec3(0.0f), glm::vec3(0.0f), 1.0f, true)) {
            caeSyncGeometry();
            debugLogAction("модель", "опущена на землю minY=0");
        }
    }

    ImGui::Separator();
    ImGui::TextUnformatted(_TR("Camera Presets & Bookmarks (Num1/3/7)", "Ракурсы и закладки камеры (Num1/3/7)"));
    if (ImGui::SmallButton(_TR("Front (Num1)", "Спереди (Num1)"))) aeroui::applyCameraPreset(4);
    ImGui::SameLine(); if (ImGui::SmallButton(_TR("Side (Num3)", "Сбоку (Num3)"))) aeroui::applyCameraPreset(0);
    ImGui::SameLine(); if (ImGui::SmallButton(_TR("Top (Num7)", "Сверху (Num7)"))) aeroui::applyCameraPreset(2);
    ImGui::SameLine(); if (ImGui::SmallButton(_TR("Iso (Num0)", "Изо (Num0)"))) aeroui::applyCameraPreset(5);
    ImGui::SameLine(); if (ImGui::SmallButton(_TR("Fit", "Вписать"))) aeroui::applyCameraPreset(6);

    for (int b = 0; b < 4; ++b) {
        char lbl[24];
        std::snprintf(lbl, sizeof(lbl), "S%d", b + 1);
        if (b > 0) ImGui::SameLine();
        if (ImGui::SmallButton(lbl)) aeroui::saveCameraBookmark(b);
        ImGui::SameLine();
        std::snprintf(lbl, sizeof(lbl), aeroui::g_cameraBookmarks[b].valid ? "Cam%d*" : "Cam%d", b + 1);
        ImGui::BeginDisabled(!aeroui::g_cameraBookmarks[b].valid);
        if (ImGui::SmallButton(lbl)) aeroui::loadCameraBookmark(b);
        ImGui::EndDisabled();
    }
    if (ImGui::Button(_TR("Clean 3D Shot (No UI, Ctrl+Shift+S)", "Чистый 3D-снимок (без UI, Ctrl+Shift+S)"))) {
        aeroCleanScreenshotRequested = true;
    }

    ImGui::Separator();
    ImGui::TextUnformatted(_TR("Mesh Doctor (Quality & Repair)", "Mesh Doctor (проверка и ремонт сетки)"));
    static MeshAuditReport s_meshAudit;
    static uint64_t s_meshAuditRev = 0xFFFFFFFFFFFFFFFFULL;
    static size_t s_meshAuditVerts = 0;
    if (!g_vertices.empty() && (s_meshAuditRev != g_modelMeshRevision || s_meshAuditVerts != g_vertices.size())) {
        s_meshAudit = meshDoctorAnalyze(g_vertices);
        s_meshAuditRev = g_modelMeshRevision;
        s_meshAuditVerts = g_vertices.size();
    }
    if (!g_vertices.empty()) {
        if (s_meshAudit.isWatertight()) {
            ImGui::TextColored(pal.okCol, "%s", _TR("Status: Watertight mesh", "Статус: герметичная сетка"));
        } else {
            ImGui::TextColored(pal.warnCol, _TR("Open edges: %d | Non-manifold: %d | Flipped: %d",
                                                "Открытых рёбер: %d | Не-manifold: %d | Инверс.: %d"),
                               s_meshAudit.boundaryEdges, s_meshAudit.nonManifoldEdges,
                               s_meshAudit.inconsistentEdges);
        }
        ImGui::TextDisabled(_TR("Tris: %d | Area: %.3f m2 | Vol: %.4f m3 | Deg: %d",
                                "Треуг.: %d | Площадь: %.3f м2 | Объём: %.4f м3 | Вырож.: %d"),
                            s_meshAudit.triangleCount, s_meshAudit.surfaceArea,
                            s_meshAudit.signedVolume, s_meshAudit.degenerateCount);
        if (ImGui::Button(_TR("Re-check Mesh", "Проверить сетку"))) {
            s_meshAudit = meshDoctorAnalyze(g_vertices);
            s_meshAuditRev = g_modelMeshRevision;
            s_meshAuditVerts = g_vertices.size();
        }
        ImGui::SameLine();
        if (ImGui::Button(_TR("Repair & Fill Holes", "Починить и залатать"))) {
            if (repairActiveMesh(true)) {
                caeSyncGeometry();
                s_meshAudit = meshDoctorAnalyze(g_vertices);
                s_meshAuditRev = g_modelMeshRevision;
                s_meshAuditVerts = g_vertices.size();
                debugLogAction("сетка", "выполнен ремонт Mesh Doctor");
            }
        }
    } else {
        ImGui::TextDisabled("%s", _TR("Load a model to inspect mesh quality.", "Загрузите модель для проверки сетки."));
    }

    ImGui::Separator();
    ImGui::TextUnformatted(_TR("NACA 4-Digit Wing Generator", "Генератор крыла NACA 4-digit"));
    static NacaWingConfig s_panelNaca;
    ImGui::InputText(_TR("NACA Code", "Код NACA"), s_panelNaca.code, sizeof(s_panelNaca.code));
    ImGui::DragFloat(_TR("Root Chord (m)", "Корн. хорда (м)"), &s_panelNaca.rootChord, 0.05f, 0.2f, 20.0f, "%.2f");
    ImGui::DragFloat(_TR("Wing Span (m)", "Размах (м)"), &s_panelNaca.span, 0.1f, 0.5f, 40.0f, "%.2f");
    ImGui::DragFloat(_TR("Taper Ratio", "Сужение"), &s_panelNaca.taperRatio, 0.02f, 0.15f, 1.5f, "%.2f");
    ImGui::DragFloat(_TR("Sweep (deg)", "Стреловидность (град)"), &s_panelNaca.sweepDeg, 0.5f, -30.0f, 55.0f, "%.1f");
    ImGui::DragFloat(_TR("Twist (deg)", "Крутка (град)"), &s_panelNaca.twistDeg, 0.25f, -15.0f, 15.0f, "%.1f");
    ImGui::DragFloat(_TR("AoA (deg)", "Угол атаки (град)"), &s_panelNaca.aoaDeg, 0.5f, -20.0f, 25.0f, "%.1f");
    if (ImGui::Button(_TR("Generate NACA Wing", "Построить крыло NACA"))) {
        if (loadGeneratedWing(s_panelNaca)) {
            caeSyncGeometry();
            debugLogAction("модель", "сгенерировано крыло NACA %s", s_panelNaca.code);
        }
    }

    ImGui::Separator();
    ImGui::TextUnformatted(_TR("3D Flow Probe & 3D Ruler", "3D-зонд потока и 3D-рулетка"));
    {
        AeroProbeToolState& prb = aeroProbeState();
        AeroMeasureState& ms = aeroMeasureState();
        if (ImGui::Checkbox(_TR("3D Probe Mode", "Режим 3D-зонда"), &prb.active)) {
            if (prb.active) ms.active = false;
        }
        ImGui::SameLine();
        if (ImGui::Checkbox(_TR("3D Ruler Mode", "Режим 3D-рулетки"), &ms.active)) {
            if (ms.active) prb.active = false;
        }
        if (ms.hasStart) {
            const glm::vec3 d = ms.delta();
            const float dist = ms.distance();
            ImGui::Text(_TR("Ruler: d = %.4f m (dx %.3f, dy %.3f, dz %.3f)",
                            "Рулетка: d = %.4f м (dx %.3f, dy %.3f, dz %.3f)"),
                        dist, d.x, d.y, d.z);
            if (ImGui::SmallButton(_TR("Clear Ruler", "Сбросить замер"))) ms.clear();
        }
        if (!prb.pinned.empty()) {
            ImGui::Text(_TR("Pinned Probes: %zu", "Закреплено проб: %zu"), prb.pinned.size());
            ImGui::SameLine();
            if (ImGui::SmallButton(_TR("Clear Probes", "Очистить пробы"))) prb.pinned.clear();
            for (size_t i = 0; i < prb.pinned.size(); ++i) {
                const AeroProbeSample& ps = prb.pinned[i];
                ImGui::TextDisabled("#%zu: (%.2f, %.2f, %.2f) |V|=%.2f m/s Cp=%.3f",
                                    i + 1, ps.worldPos.x, ps.worldPos.y, ps.worldPos.z, ps.speed, ps.cp);
            }
        }
    }

    ImGui::Separator();
    // Language selector duplicate in Display for convenience
    int langIdx = (int)currentLanguage;
    const char* langItems[] = {"English", "Русский"};
    if (ImGui::Combo(_TR("Language / Язык", "Язык / Language"), &langIdx, langItems, 2)) {
        currentLanguage = (Language)langIdx;
    }
    ImGui::Text("%s: WASD+QE move, RMB/MMB drag rotate, Wheel zoom, F1-F6, Ctrl+R reset, F5 screenshot, F6 CSV",
        _TR("Controls", "Управление"));
}


}

} // namespace aeros_ui_int
