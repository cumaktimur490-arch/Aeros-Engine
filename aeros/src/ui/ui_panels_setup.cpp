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

void drawModelSetupPanels(const aeroui::ThemePalette& pal) {
(void)pal;
if (uiSelectedLeaf == 1 && ImGui::CollapsingHeader(_TR("Language / Язык", "Язык / Language"), ImGuiTreeNodeFlags_DefaultOpen)) {
    int langIdx = (int)currentLanguage;
    const char* langItems[] = {"English", "Русский"};
    if (ImGui::Combo(_TR("Language", "Язык"), &langIdx, langItems, 2)) {
        currentLanguage = (Language)langIdx;
        // Note: font with Cyrillic already loaded, but we may need to rebuild? ImGui handles it
        std::cout << "[Lang] Switched to: " << getCurrentLanguageName() << std::endl;
    }
    ImGui::Text("%s: %s", _TR("Current", "Текущий"), getCurrentLanguageName());
    ImGui::Separator();
    // v1.34.0 — стартовый экран: как открыть сейчас и показывать ли при запуске.
    if (ImGui::Button(_TR("Open main menu now", "Открыть главное меню сейчас"))) {
        aeroStartScreen = true;
        debugLogAction("настройки", "стартовый экран открыт вручную");
    }
    ImGui::Checkbox(_TR("Show main menu on startup", "Показывать главное меню при запуске"),
                    &aeroStartScreenOnStartup);
    ImGui::TextDisabled("%s", _TR("The start screen lists recent models and demo bodies; Esc closes it.",
                                  "Стартовый экран показывает недавние модели и демо-тела; Esc его закрывает."));
    // v1.35.0 — автосохранение исследования
    ImGui::Checkbox(_TR("Autosave the study every 5 minutes", "Автосохранять исследование раз в 5 минут"),
                    &aeroAutosaveStudies);
    ImGui::TextDisabled("%s", _TR("Writes aeros_autosave.aerosproj next to the program; your own file is never overwritten.",
                                  "Пишет aeros_autosave.aerosproj рядом с программой; ваш файл проекта не перезаписывается."));
    ImGui::Separator();
    ImGui::TextWrapped("%s", _TR(
        "All UI elements support both English and Russian. Switch language anytime.",
        "Весь интерфейс поддерживает русский и английский. Переключайте язык в любой момент."));
}

if (uiSelectedLeaf == 2 && ImGui::CollapsingHeader(_TR("Performance", "Производительность"), ImGuiTreeNodeFlags_DefaultOpen)) {
    ImGui::Text("%s: %.2f ms (%.1f FPS) | LBM: %.2f ms",
        _TR("Frame", "Кадр"), perfFrameMs, perfFrameMs>1e-3f?1000.0f/perfFrameMs:0, perfLBMms);
    ImGui::Text("%s: %.2f ms | %s: %.2f ms | %s: %.2f ms",
        _TR("Streamlines", "Линии тока"), perfStreamlinesMs,
        _TR("Forces", "Силы"), perfForcesMs,
        _TR("Voxel", "Воксель"), perfVoxelMs);
    if (lbmInitialized) {
        int total = lbmNx*lbmNy*lbmNz;
        int stepsDone = (physClock.fixed && physClock.latticeSteps > 0)
                            ? physClock.latticeSteps : lbmParams.stepsPerFrame;
        if (stepsDone < 1) stepsDone = 1;
        float mlups = (total * stepsDone) / (lbmTimeMs > 0 ? lbmTimeMs : 1.0f) / 1000.0f;
        ImGui::Text("LBM: %d %s | %.2f MLUPS (%d %s) | %.1f ms | TKE %.4f",
            total, _TR("cells", "ячеек"), mlups, stepsDone,
            _TR("steps/frame", "шагов/кадр"), lbmTimeMs, lbmTKE);
        ImGui::Text("Re: %.0f | Conv: %.2e | %s: %d | %s",
            lbmReynolds, lbmConvergence, _TR("Steps", "Шагов"), lbmCurrentStep, lbmConverged?_TR("YES","ДА"):_TR("NO","НЕТ"));
        ImGui::Text("%s: [%.2f, %.2f] | MaxVel LB %.3f World %.2f m/s",
            _TR("Pressure", "Давление"), lbmPressureMin, lbmPressureMax, lbmMaxVelocityLB, lbmMaxVelocityWorld);
        ImGui::Text("%s: RMS drho %.3e | dUmax %.3e", _TR("Residual", "Остаток"), lbmResidualRho, lbmResidualU);
        if (lbmNegativePops > 0 || lbmBadPops > 0)
            ImGui::TextColored(pal.warnCol,
                               "%s: %lld | %s: %lld",
                               _TR("negative populations", "отрицательных популяций"), lbmNegativePops,
                               _TR("replaced (non-physical)", "заменено (нефизических)"), lbmBadPops);
        else
            ImGui::Text("%s: 0 | %s: 0", _TR("negative populations", "отрицательных популяций"),
                        _TR("replaced (non-physical)", "заменено (нефизических)"));
        ImGui::Text("%s: %s %lld | %s %lld | %s %lld | %s %lld | %s %lld",
                    _TR("Diagnostics per step", "Диагностика за шаг"),
                    _TR("rho out of [0.5;1.5]", "rho вне [0.5;1.5]"), lbmRhoOutOfRange,
                    _TR("rho NaN", "rho NaN"), lbmRhoNonFinite,
                    _TR("|u|>0.3 limited", "|u|>0.3 ограничено"), lbmULimited,
                    _TR("p NaN", "p NaN"), lbmPressureNonFinite,
                    _TR("Cp NaN (triangles)", "Cp NaN (треугольников)"), aeroCpNonFinite);
        ImGui::Text("%s: %.3e %s | Cs %.3f", _TR("TKE (m2/s2)", "TKE (м2/с2)"), lbmTKE,
                    _TR("subgrid", "подсеточная"), lbmParams.smagorinskyC);
    }
    ImGui::Checkbox(_TR("Show Perf Graph", "Показывать график"), &aeroShowPerfGraph);
    ImGui::Checkbox(_TR("Show Memory Usage", "Показывать память"), &aeroShowMemoryUsage);
    if (aeroShowPerfGraph) {
        static float frameHistory[100] = {0};
        static int histIdx = 0;
        frameHistory[histIdx] = perfFrameMs;
        histIdx = (histIdx+1)%100;
        char overlay[64];
        snprintf(overlay, sizeof(overlay), "%s %.1f ms", _TR("Frame", "Кадр"), perfFrameMs);
        ImGui::PlotLines(_TR("Frame Time", "Время кадра"), frameHistory, 100, histIdx, overlay, 0, 100, ImVec2(0,60));
    }

    ImGui::Separator();
    ImGui::TextColored(pal.accent, "%s", _TR("Camera Orbit Benchmark", "Бенчмарк облёта камеры"));
    ImGui::TextDisabled("%s", _TR("Orbits camera around the model from all angles without modifying flow or solver.",
                                  "Круговой облёт модели со всех сторон без изменения потоков и расчёта."));
    {
        CameraOrbitBenchmark& cb = cameraOrbitBench();
        const bool hasModel = !g_vertices.empty();

        if (!cb.active) {
            ImGui::BeginDisabled(!hasModel);
            if (ImGui::Button(_TR("Start Orbit Benchmark", "Запустить облёт"))) {
                cb.autoExitOnFinish = false;
                cb.start(cameraPos, cameraFront, cameraUp, yaw, pitch, fov, center);
                debugLogAction("бенчмарк", "старт облёта камеры (%d об., %.0f град/с, freeze=%d)",
                               cb.targetTurns, cb.speedDegPerSec, cb.freezeFlow ? 1 : 0);
            }
            ImGui::EndDisabled();
            if (!hasModel) {
                ImGui::SameLine();
                ImGui::TextDisabled("%s", _TR("(load a model first)", "(сначала загрузите модель)"));
            }
        } else {
            if (ImGui::Button(_TR("Stop Benchmark", "Остановить"))) {
                cb.stop(cameraPos, cameraFront, cameraUp, yaw, pitch, fov);
                debugLogAction("бенчмарк", "облёт камеры остановлен вручную (%d кадров)",
                               (int)cb.frameMsHistory.size());
            }
            ImGui::SameLine();
            ImGui::TextColored(pal.okCol, "%s", _TR("Running...", "Идёт прогон..."));
        }

        ImGui::BeginDisabled(cb.active);
        ImGui::SliderInt(_TR("Turns (0 = continuous)", "Обороты (0 = цикл)"), &cb.targetTurns, 0, 10);
        ImGui::SliderFloat(_TR("Orbit speed (deg/s)", "Скорость (град/с)"), &cb.speedDegPerSec, 15.0f, 360.0f, "%.0f");
        ImGui::SliderFloat(_TR("Vertical sweep (deg)", "Обзор по вертикали (град)"), &cb.elevAmpDeg, 0.0f, 65.0f, "%.0f");
        ImGui::SliderFloat(_TR("Distance (x size)", "Дистанция (x габарит)"), &cb.distScale, 1.0f, 6.0f, "%.2fx");
        ImGui::Checkbox(_TR("Freeze flow & solver (camera-only)", "Не менять потоки (только камера)"), &cb.freezeFlow);
        ImGui::Checkbox(_TR("Restore camera after run", "Вернуть камеру после прогона"), &cb.restoreCameraOnStop);
        ImGui::EndDisabled();

        if (cb.active) {
            if (cb.targetTurns > 0) {
                char pbuf[48];
                std::snprintf(pbuf, sizeof(pbuf), "%.0f%%", cb.progressRatio() * 100.0f);
                ImGui::ProgressBar(cb.progressRatio(), ImVec2(-1.0f, 0.0f), pbuf);
            }
            ImGui::Text("Az %.1f deg | El %.1f deg | %d %s | %.2f s",
                        cb.currentAzimuthDeg, cb.currentElevDeg,
                        (int)cb.frameMsHistory.size(), _TR("frames", "кадров"),
                        cb.elapsedSec);
        }

        if (cb.hasResult()) {
            const CameraBenchmarkSummary s = cb.computeSummary();
            ImGui::Text("%s: %.1f FPS | 1%% Low: %.1f FPS",
                        _TR("Average", "Среднее"), s.avgFps, s.onePercentLowFps);
            ImGui::Text("Frame ms: %.2f avg | %.2f p95 | %.2f min | %.2f max (%d %s, %.2f s)",
                        s.avgMs, s.p95Ms, s.minMs, s.maxMs,
                        s.frames, _TR("frames", "кадров"), s.totalSec);

            const int totalN = (int)cb.frameMsHistory.size();
            const int showN = std::min(totalN, 180);
            const float* ptr = cb.frameMsHistory.data() + (totalN - showN);
            const float plotMax = (float)std::max(33.3, s.maxMs * 1.15);
            ImGui::PlotLines("##camBenchPlot", ptr, showN, 0,
                             _TR("Frame ms (orbit)", "Кадр, мс (облёт)"),
                             0.0f, plotMax, ImVec2(-1.0f, 52.0f));

            if (ImGui::Button(_TR("Save benchmark CSV", "Сохранить CSV бенчмарка"))) {
                const std::string csvPath = "aeros_cam_bench.csv";
                const char* rName = isRendererVulkan() ? "Vulkan" : "OpenGL";
                if (cb.saveCsv(csvPath, rName)) {
                    debugLogAction("бенчмарк", "сохранён CSV: %s", csvPath.c_str());
                }
            }
            if (!cb.lastCsvPath.empty()) {
                ImGui::SameLine();
                ImGui::TextDisabled("%s", cb.lastCsvPath.c_str());
            }
        }
    }
}

if (uiSelectedLeaf == 3 && ImGui::CollapsingHeader(_TR("Upscaling (FSR) & Rendering", "Масштабирование (FSR) и рендер"), ImGuiTreeNodeFlags_DefaultOpen)) {
    ImGui::Text("%s: %.2f ms | %s: %.2f ms | %s: %d tris culled",
        _TR("FSR", "ФСР"), perfFSRms,
        _TR("Culling", "Отсечение"), perfCullingMs,
        _TR("Culled", "Отсечено"), perfCulledTriangles);
    ImGui::Text("%s: %.2f -> %dx%d",
        _TR("Scale", "Масштаб"),
        fsrCurrentScale,
        (int)(display_w*fsrCurrentScale), (int)(display_h*fsrCurrentScale));

    ImGui::Separator();
    ImGui::Text("%s:", _TR("AMD FSR 1.0 — Super Resolution", "AMD FSR 1.0 — Супер Разрешение"));
    ImGui::Checkbox(_TR("Enable FSR", "Включить FSR"), &fsrEnabled);
    if (fsrEnabled) {
        const char* fsrModesEn[] = {"Off (Native)", "Ultra Quality (77%)", "Quality (67%)", "Balanced (59%)", "Performance (50%)", "Ultra Perf (33%)"};
        const char* fsrModesRu[] = {"Выкл (Натив)", "Ультра Качество (77%)", "Качество (67%)", "Баланс (59%)", "Производительность (50%)", "Ультра Произв (33%)"};
        int modeIdx = (int)fsrMode;
        if (isRussian()) {
            if (ImGui::Combo(_TR("FSR Mode", "Режим FSR"), &modeIdx, fsrModesRu, IM_ARRAYSIZE(fsrModesRu))) {
                fsrMode = (FSRMode)modeIdx;
                fsrRenderScale = getFSRScale(modeIdx);
                if (!fsrDynamicRes) fsrCurrentScale = fsrRenderScale;
                resizeFSR(display_w, display_h);
            }
        } else {
            if (ImGui::Combo("FSR Mode", &modeIdx, fsrModesEn, IM_ARRAYSIZE(fsrModesEn))) {
                fsrMode = (FSRMode)modeIdx;
                fsrRenderScale = getFSRScale(modeIdx);
                if (!fsrDynamicRes) fsrCurrentScale = fsrRenderScale;
                resizeFSR(display_w, display_h);
            }
        }
        ImGui::SliderFloat(_TR("Sharpness (RCAS)", "Резкость (RCAS)"), &fsrSharpness, 0.0f, 1.0f, "%.2f");
        ImGui::Checkbox(_TR("Use RCAS Sharpening", "Использовать RCAS резкость"), &fsrUseRCAS);
        ImGui::Checkbox(_TR("Dynamic Resolution", "Динамическое разрешение"), &fsrDynamicRes);
        if (fsrDynamicRes) {
            ImGui::SliderFloat(_TR("Target FPS", "Целевой FPS"), &fsrTargetFPS, 15.0f, 144.0f, "%.0f");
            ImGui::Text("Current Scale: %.3f (%.0f%%)", fsrCurrentScale, fsrCurrentScale*100.0f);
        }
        ImGui::Checkbox(_TR("Show FSR Debug", "Показывать отладку FSR"), &fsrShowDebug);
        if (fsrShowDebug) {
            ImGui::Text("Render: %dx%d -> Display: %dx%d",
                (int)(display_w*fsrCurrentScale), (int)(display_h*fsrCurrentScale),
                display_w, display_h);
            ImGui::Text("Gain: %.2fx pixels, %.1f%% perf",
                1.0f/(fsrCurrentScale*fsrCurrentScale),
                (1.0f - fsrCurrentScale*fsrCurrentScale)*100.0f);
        }
    }

    ImGui::Separator();
    ImGui::Text("%s:", _TR("General Optimizations", "Общие оптимизации"));
    ImGui::Checkbox(_TR("Frustum Culling", "Отсечение пирамидой"), &optFrustumCulling);
    ImGui::Checkbox(_TR("Early-Z (opaque first)", "Early-Z (непрозрачные первыми)"), &optEarlyZ);
    ImGui::Checkbox(_TR("LOD System", "Система LOD"), &optLOD);
    ImGui::Checkbox(_TR("VRS (periphery low-res)", "VRS (периферия низкое разрешение)"), &optVRS);
    ImGui::Checkbox(_TR("Async Compute (LBM thread)", "Асинхронные вычисления (LBM поток)"), &optAsyncCompute);
    ImGui::Checkbox(_TR("Meshlet Culling", "Отсечение мешлетов"), &optMeshletCulling);
    if (optLOD) {
        ImGui::SliderFloat(_TR("LOD Distance", "Дистанция LOD"), &optLODDistance, 0.5f, 10.0f, "%.1f");
    }

    ImGui::Separator();
    ImGui::Text("%s:", _TR("Frame Pacing & VSync", "Синхронизация кадров"));
    ImGui::Checkbox(_TR("VSync", "Верт. синхронизация"), &vsyncEnabled);
    ImGui::Checkbox(_TR("Limit FPS", "Ограничить FPS"), &limitFPS);
    if (limitFPS) ImGui::SliderFloat(_TR("Max FPS", "Макс FPS"), &maxFPS, 15.0f, 240.0f, "%.0f");
    ImGui::Checkbox(_TR("Frame Pacing", "Плавность кадров"), &optFramePacing);
    if (optFramePacing) ImGui::SliderFloat(_TR("Target FPS", "Целевой FPS"), &optTargetFPS, 15.0f, 144.0f, "%.0f");
}

if (uiSelectedLeaf == 4 && ImGui::CollapsingHeader(_TR("Frame Generation", "Генерация кадров"), ImGuiTreeNodeFlags_DefaultOpen)) {
    ImGui::Text("%s: %.2f ms | Motion: %.2f ms | Interp: %.2f ms | Eff FPS: %.1f",
        _TR("FG", "ГП"), perfFGms, perfMotionMs, perfInterpMs, fgEffectiveFPS);
    ImGui::Text("%s: %d real + %d gen = %d total | %s: %s",
        _TR("Frames", "Кадры"), fgRealCount, fgGeneratedCount, fgRealCount+fgGeneratedCount,
        _TR("History", "История"), fgHasHistory ? _TR("YES","ДА") : _TR("NO","НЕТ"));

    ImGui::Separator();
    ImGui::Checkbox(_TR("Enable Frame Generation", "Включить генерацию кадров"), &fgEnabled);
    if (fgEnabled) {
        const char* fgModesEn[] = {"Off", "2x — 1 gen / 2x FPS", "3x — 2 gen / 3x FPS", "4x — 3 gen / 4x FPS"};
        const char* fgModesRu[] = {"Выкл", "2x — 1 сген / 2x FPS", "3x — 2 сген / 3x FPS", "4x — 3 сген / 4x FPS"};
        int fgIdx = (int)fgMode;
        if (isRussian()) {
            if (ImGui::Combo(_TR("FG Mode", "Режим ГП"), &fgIdx, fgModesRu, IM_ARRAYSIZE(fgModesRu))) {
                fgMode = (FGMode)fgIdx;
            }
        } else {
            if (ImGui::Combo("FG Mode", &fgIdx, fgModesEn, IM_ARRAYSIZE(fgModesEn))) {
                fgMode = (FGMode)fgIdx;
            }
        }
        ImGui::SliderFloat(_TR("Blend Strength", "Сила бленда"), &fgBlendStrength, 0.0f, 1.0f, "%.2f");
        ImGui::Checkbox(_TR("Use Motion Vectors (camera)", "Использовать векторы движения (камера)"), &fgUseMotionVectors);
        ImGui::Checkbox(_TR("Use Optical Flow (fallback)", "Использовать оптический поток (запасной)"), &fgUseOpticalFlow);
        ImGui::Checkbox(_TR("Low Latency", "Низкая задержка"), &fgLowLatency);
        ImGui::Checkbox(_TR("Async Generation", "Асинхронная генерация"), &fgAsync);
        ImGui::Checkbox(_TR("Show FG Debug (motion/occlusion)", "Показывать отладку ГП (движение/окклюзия)"), &fgShowDebug);
        if (fgShowDebug) {
            ImGui::TextDisabled("%s: red = occlusion, gray = motion magnitude", _TR("Debug", "Отладка"));
        }
        ImGui::Separator();
        ImGui::Text("Multiplier: %dx | Effective: %.1f FPS (from %.1f real)",
            getFGMultiplier((int)fgMode), fgEffectiveFPS, deltaTime>1e-6f?1.0f/deltaTime:0);
        ImGui::Text("Real: %d | Generated: %d | Total: %d",
            fgRealCount, fgGeneratedCount, fgRealCount+fgGeneratedCount);
    }
}

if (uiSelectedLeaf == 5 && ImGui::CollapsingHeader(_TR("Aerodynamic Visualization", "Аэродинамическая визуализация"), ImGuiTreeNodeFlags_DefaultOpen)) {
    const char* visModesEn[] = {
        "Pressure Cp",
        "Velocity |U|",
        "Vorticity |w|",
        "Q-Criterion",
        "Turbulent KE (TKE)",
        "Skin Friction Cf",
        "Boundary Layer",
        "Mach Number",
        "Helicity",
        "Total Pressure",
        "Schlieren |∇ρ|",
        "Shadowgraph ∇²ρ",
        "Volumetric Smoke",
        "Shock Waves",
        "Aeroacoustics (Lighthill)",
        "Temperature",
        "LIC Surface"
    };
    const char* visModesRu[] = {
        "Давление Cp",
        "Скорость |U|",
        "Завихренность |w|",
        "Q-критерий (вихри)",
        "Турбулентная энергия TKE",
        "Трение Cf",
        "Погранслой",
        "Число Маха",
        "Спиральность",
        "Полное давление",
        "Шлирен |∇ρ|",
        "Теневой ∇²ρ",
        "Объёмный дым",
        "Скачки уплотнения",
        "Аэроакустика (Lighthill)",
        "Температура",
        "Поверхностный LIC"
    };
    int visIdx = (int)aeroVisMode;
    if (isRussian()) {
        if (ImGui::Combo(_TR("Visualization", "Визуализация"), &visIdx, visModesRu, IM_ARRAYSIZE(visModesRu))) {
            aeroVisMode = (AeroVisMode)visIdx;
            if (showPressure) updateVertexColors();
        }
    } else {
        if (ImGui::Combo("Visualization", &visIdx, visModesEn, IM_ARRAYSIZE(visModesEn))) {
            aeroVisMode = (AeroVisMode)visIdx;
            if (showPressure) updateVertexColors();
        }
    }
    const char* cmapModesEn[] = { "Rainbow", "Viridis", "Parula", "CoolWarm" };
    const char* cmapModesRu[] = { "Радуга", "Viridis", "Parula", "CoolWarm" };
    if (isRussian()) {
        if (ImGui::Combo("Цветовая схема", &aeroColorMap, cmapModesRu, IM_ARRAYSIZE(cmapModesRu))) {
            if (showPressure) updateVertexColors();
            computeStreamlines();
        }
    } else {
        if (ImGui::Combo("Color Map", &aeroColorMap, cmapModesEn, IM_ARRAYSIZE(cmapModesEn))) {
            if (showPressure) updateVertexColors();
            computeStreamlines();
        }
    }
    ImGui::Checkbox(_TR("Color Streamlines by Velocity", "Окраска линий тока по скорости"), &aeroColorStreamlinesByVelocity);
    ImGui::Checkbox(_TR("Highlight Flow Separation", "Подсветка отрыва потока"), &aeroShowSeparation);
    ImGui::Checkbox(_TR("Show Wake", "Показывать след"), &aeroShowWake);
    if (aeroShowWake) ImGui::SliderFloat(_TR("Wake Opacity", "Прозрачность следа"), &aeroWakeOpacity, 0.0f, 1.0f);
    ImGui::Checkbox(_TR("Show Vortices (Q)", "Показывать вихри (Q)"), &aeroShowVortices);
    ImGui::Checkbox(_TR("Show Boundary Layer", "Показывать погранслой"), &aeroShowBoundaryLayer);
    ImGui::Checkbox(_TR("PBR Lighting", "PBR освещение"), &aeroUseRealisticLighting);
    if (ImGui::Checkbox(_TR("Ground Effect", "Эффект земли"), &aeroGroundEffect)) {
        lbmParams.useGround = aeroGroundEffect;
        lbmParams.groundHeight = aeroGroundHeight;
    }
    if (aeroGroundEffect) {
        if (ImGui::SliderFloat(_TR("Ground Height", "Высота земли"), &aeroGroundHeight, -2.0f, 2.0f, "%.2f")) {
            lbmParams.groundHeight = aeroGroundHeight;
        }
        lbmParams.useGround = true;
    }
    ImGui::Checkbox(_TR("Show Ground Plane", "Показывать землю"), &showGroundPlane);
    if (showGroundPlane) {
        ImGui::SliderFloat(_TR("Ground Alpha", "Прозрачность земли"), &groundAlpha, 0.1f, 1.0f);
        ImGui::ColorEdit3(_TR("Ground Color", "Цвет земли"), &groundColor[0]);
    }
    if (ImGui::Checkbox(_TR("CFD Field Slice", "Срез поля CFD"), &showSlicePlane)) aeroShowSlice = showSlicePlane;
    if (showSlicePlane) {
        ImGui::Checkbox(_TR("Enable Aero Slice", "Включить аэро-срез"), &aeroShowSlice);
        const char* axisNames[] = {"X","Y","Z"};
        ImGui::Combo(_TR("Slice Axis", "Ось среза"), &aeroSliceAxis, axisNames, 3);
        ImGui::SliderFloat(_TR("Slice Pos", "Позиция среза"), &aeroSlicePos, -0.5f, 1.5f, "%.2f");
        ImGui::SliderFloat(_TR("Field Size Scale", "Размер области среза"), &aeroSliceSizeScale, 0.5f, 6.0f, "%.2fx");
        ImGui::SliderFloat(_TR("Wake Extension", "Удлинение следа"), &aeroSliceExtendBehind, 0.0f, 5.0f, "%.2f L");
        ImGui::SliderFloat(_TR("Slice Alpha", "Прозрачность среза"), &aeroSliceAlpha, 0.1f, 1.0f, "%.2f");
    }
    if (lbmParams.enabled) {
        ImGui::BeginDisabled(true);
        bool machOff = false;
        ImGui::Checkbox(_TR("Mach Effects (analytical compressible only)",
                            "Эффекты Маха (только аналитический режим)"), &machOff);
        ImGui::EndDisabled();
        ImGui::TextDisabled("  %s", _TR("D3Q19 LBM is incompressible; disable LBM for compressible/supersonic",
                                        "D3Q19 LBM несжимаем; для сжимаемости отключите LBM"));
    } else {
        ImGui::Checkbox(_TR("Mach Effects (compressibility)", "Эффекты Маха (сжимаемость)"), &aeroMachEffects);
        if (aeroMachEffects) {
            ImGui::SliderFloat(_TR("Mach Threshold", "Порог Маха"), &aeroMachThreshold, 0.1f, 1.0f);
        }
    }
    ImGui::Separator();
    ImGui::TextColored(pal.textMuted, "%s", _TR("Additional Fields", "Дополнительные поля"));
    ImGui::Checkbox(_TR("Surface Streamlines", "Поверхностные линии тока"), &aeroSurfaceStreamlines);
    ImGui::Checkbox(_TR("Adaptive LBM Steps", "Адаптивные шаги LBM"), &aeroAdaptiveLBM);
    ImGui::Checkbox(_TR("Show Helicity", "Показывать спиральность"), &aeroShowHelicity);
    ImGui::Checkbox(_TR("Show Total Pressure", "Показывать полное давление"), &aeroShowTotalPressure);
    ImGui::Separator();
    ImGui::TextColored(pal.textMuted, "%s", _TR("Reference Area (Cd/Cl)", "Характерная площадь (Cd/Cl)"));
    ImGui::Checkbox(_TR("Auto Ref Area", "Авто площадь"), &aeroAutoRefArea);
    if (!aeroAutoRefArea) ImGui::SliderFloat(_TR("Ref Area", "Площадь"), &aeroRefArea, 0.01f, 20.0f, "%.3f m2");
    else ImGui::Text("Auto: %.4f m2 (from BB) | Re=%.0f", aeroRefArea, aeroReNumber);
    ImGui::Separator();
    ImGui::TextColored(pal.textMuted, "%s", _TR("Quick Presets", "Быстрые пресеты"));
    if (ImGui::Button(_TR("Ground Vehicle", "Автомобиль"))) {
        aeroVisMode = AeroVisMode::Pressure;
        aeroGroundEffect = true;
        aeroGroundHeight = 0.0f;
        aeroColorStreamlinesByVelocity = true;
        aeroShowSeparation = true;
        aeroShowWake = true;
        showGroundPlane = true;
        aeroColorMap = 0;
        lbmParams.enabled = true;
        lbmParams.useGround = true;
        lbmParams.stepsPerFrame = 5;
        lbmParams.tau = 0.55f;
        lbmParams.useTurbulence = true;
        lbmParams.useConvectiveOutlet = true;
        lbmParams.inletTurbulence = 0.02f;
        aeroAdaptiveLBM = true;
        if (lbmInitialized) resetLBM(); else initLBM();
        updateVertexColors(); computeStreamlines();
    }
    ImGui::SameLine();
    if (ImGui::Button(_TR("UAV / Velocity", "БПЛА / Скорость"))) {
        aeroVisMode = AeroVisMode::VelocityMagnitude;
        aeroGroundEffect = false;
        aeroColorStreamlinesByVelocity = true;
        aeroShowWake = true;
        aeroColorMap = 0;
        lbmParams.enabled = true;
        lbmParams.stepsPerFrame = 3;
        lbmParams.tau = 0.6f;
        lbmParams.useGround = false;
        if (lbmInitialized) resetLBM(); else initLBM();
        updateVertexColors(); computeStreamlines();
    }
    ImGui::SameLine();
    if (ImGui::Button(_TR("Airfoil Cp", "Профиль Cp"))) {
        aeroVisMode = AeroVisMode::Pressure;
        aeroGroundEffect = false;
        aeroColorStreamlinesByVelocity = false;
        aeroShowWake = true;
        aeroColorMap = 0;
        lbmParams.enabled = true;
        lbmParams.stepsPerFrame = 4;
        lbmParams.useGround = false;
        if (lbmInitialized) resetLBM(); else initLBM();
        updateVertexColors(); computeStreamlines();
    }
    if (ImGui::Button(_TR("Vorticity Wake", "Вихревой след"))) {
        aeroVisMode = AeroVisMode::Vorticity;
        aeroColorMap = 0;
        aeroShowWake = true;
        aeroShowVortices = true;
        wakeStrength = 1.0f;
        wakeLength = 15.0f;
        lbmParams.enabled = true;
        lbmParams.useTurbulence = true;
        lbmParams.smagorinskyC = 0.15f;
        if (lbmInitialized) resetLBM(); else initLBM();
        updateVertexColors(); computeStreamlines();
    }
    ImGui::SameLine();
    if (ImGui::Button(_TR("Mach Field", "Поле Маха"))) {
        aeroVisMode = AeroVisMode::MachNumber;
        aeroColorMap = 0;
        aeroMachEffects = true;
        aeroShowMach = true;
        flowSpeed = 100.0f;
        updateVertexColors(); computeStreamlines();
    }
    ImGui::SameLine();
    if (ImGui::Button(_TR("Helicity", "Спиральность"))) {
        aeroVisMode = AeroVisMode::Helicity;
        aeroColorMap = 0;
        aeroShowHelicity = true;
        lbmParams.enabled = true;
        if (lbmInitialized) resetLBM(); else initLBM();
        updateVertexColors(); computeStreamlines();
    }
    if (ImGui::Button(_TR("Viridis Map", "Схема Viridis"))) {
        aeroColorMap = 1;
        updateVertexColors(); computeStreamlines();
    }
    ImGui::SameLine();
    if (ImGui::Button(_TR("Enable LBM", "Включить LBM"))) {
        lbmParams.enabled = true;
        lbmParams.useConvectiveOutlet = true;
        lbmParams.useTurbulence = true;
        lbmParams.inletTurbulence = 0.02f;
        aeroAdaptiveLBM = true;
        if (lbmInitialized) shutdownLBM();
        lbmActivateWithPrecompute(8);
        if (showStreamlines) computeStreamlines();
        updateVertexColors();
    }
    ImGui::SameLine();
    if (ImGui::Button(_TR("Disable LBM", "Отключить LBM"))) {
        lbmParams.enabled = false;
        shutdownLBM();
    }
    ImGui::Separator();
    ImGui::TextColored(pal.textMuted, "%s", _TR("Optical & Diagnostic Presets", "Оптика и диагностика"));
    if (ImGui::Button(_TR("Schlieren Optics", "Шлирен-оптика"))) {
        aeroVisMode = AeroVisMode::Schlieren;
        aeroSchlierenEnabled = true;
        aeroSchlierenSensitivity = 1.2f;
        aeroSchlierenColor = true;
        aeroColorMap = 0;
        updateVertexColors();
    }
    ImGui::SameLine();
    if (ImGui::Button(_TR("Shock Waves (Supersonic)", "Скачки (Сверхзвук)"))) {
        aeroVisMode = AeroVisMode::ShockWaves;
        aeroShowShockWaves = true;
        aeroShowMachCone = true;
        flowSpeed = 400.0f;
        aeroMachEffects = true;
        updateVertexColors();
    }
    if (ImGui::Button(_TR("Vortex Tubes", "Вихревые трубки"))) {
        aeroShowVortexTubes = true;
        aeroVortexTubeCount = 20;
        aeroVortexTubeRadius = 0.03f;
        aeroVisMode = AeroVisMode::QCriterion;
        updateVertexColors();
    }
    ImGui::SameLine();
    if (ImGui::Button(_TR("Flight Mode", "Режим полета"))) {
        aeroFlightMode = !aeroFlightMode;
        if (aeroFlightMode) {
            aeroFlightMass = 1.0f;
            aeroFlightThrust = 5.0f;
            resetFlightDynamics();
        }
    }
    ImGui::SameLine();
    if (ImGui::Button(_TR("Aeroacoustic Noise", "Аэроакустика"))) {
        aeroVisMode = AeroVisMode::AeroAcoustic;
        aeroShowAeroAcoustic = true;
        updateVertexColors();
    }
    if (ImGui::Button(_TR("Temperature (Heating)", "Температура (Нагрев)"))) {
        aeroVisMode = AeroVisMode::Temperature;
        aeroShowTemperature = true;
        updateVertexColors();
    }
    ImGui::SameLine();
    if (ImGui::Button(_TR("LIC Surface Flow", "LIC Поверхность"))) {
        aeroVisMode = AeroVisMode::LIC;
        aeroShowLIC = true;
        updateVertexColors();
    }
}

if (uiSelectedLeaf == 6 && ImGui::CollapsingHeader(_TR("Flow Effects & 6-DoF Flight", "Эффекты потока и полёт 6-DoF"), ImGuiTreeNodeFlags_DefaultOpen)) {
    ImGui::Separator();
    ImGui::TextColored(pal.textMuted, "%s", _TR("Schlieren & Shadowgraph", "Шлирен и теневой метод"));
    ImGui::Checkbox(_TR("Enable Schlieren", "Включить шлирен"), &aeroSchlierenEnabled);
    if (aeroSchlierenEnabled) {
        ImGui::SliderFloat(_TR("Sensitivity", "Чувствительность"), &aeroSchlierenSensitivity, 0.1f, 5.0f, "%.2f");
        ImGui::SliderFloat(_TR("Cutoff", "Отсечка"), &aeroSchlierenCutoff, 0.0f, 1.0f);
        ImGui::Checkbox(_TR("Color Schlieren", "Цветной шлирен"), &aeroSchlierenColor);
        const char* schlModes[] = {"Schlieren |∇ρ|", "Shadowgraph ∇²ρ"};
        ImGui::Combo(_TR("Mode", "Режим"), &aeroSchlierenMode, schlModes, 2);
        ImGui::Text("  %s: |∇ρ| ~ |∇p|/(R T) — shows density gradients", _TR("Physics", "Физика"));
        ImGui::Text("  %s: knife edge blocks 50%% light, gradient shifts image", _TR("Optics", "Оптика"));
    }
    ImGui::Separator();
    ImGui::Text("%s:", _TR("Shock Waves — Supersonic (θ-β-M)", "Скачки — Сверхзвук (θ-β-M)"));
    if (lbmParams.enabled) {
        ImGui::BeginDisabled(true);
        bool shockOff = false;
        ImGui::Checkbox(_TR("Show Shock Waves (analytical supersonic only)",
                            "Показывать скачки (только аналитический сверхзвук)"), &shockOff);
        ImGui::EndDisabled();
    } else {
        ImGui::Checkbox(_TR("Show Shock Waves", "Показывать скачки"), &aeroShowShockWaves);
    }
    if (!lbmParams.enabled && aeroShowShockWaves) {
        ImGui::SliderFloat(_TR("Shock Opacity", "Прозрачность скачка"), &aeroShockOpacity, 0.1f, 1.0f);
        ImGui::Checkbox(_TR("Mach Cone", "Конус Маха"), &aeroShowMachCone);
        ImGui::Checkbox(_TR("Expansion Fans", "Волны разрежения"), &aeroShowExpansionFans);
        float mach = flowSpeed / (speedOfSound+1e-6f);
        float mu = (mach>1.0f) ? asinf(1.0f/mach)*57.29578f : 90.0f;
        ImGui::Text("  Mach: %.2f | μ (Mach angle): %.1f° | β (shock): %.1f°", mach, mu, aeroShockAngle);
        ImGui::Text("  Physics: tanθ = 2cotβ(M²sin²β-1)/(M²(γ+cos2β)+2)");
        ImGui::Text("  Prandtl-Meyer: ν(M)=√((γ+1)/(γ-1)) atan(√((γ-1)/(γ+1)(M²-1))) - atan(√(M²-1))");
    }
    ImGui::Separator();
    ImGui::Text("%s:", _TR("Vortex Tubes — Q-criterion & λ2", "Вихревые трубки — Q и λ2"));
    ImGui::Checkbox(_TR("Show Vortex Tubes", "Показывать трубки"), &aeroShowVortexTubes);
    if (aeroShowVortexTubes) {
        ImGui::SliderFloat(_TR("Tube Radius", "Радиус трубки"), &aeroVortexTubeRadius, 0.005f, 0.1f, "%.3f");
        ImGui::SliderFloat(_TR("Opacity", "Прозрачность"), &aeroVortexTubeOpacity, 0.1f, 1.0f);
        ImGui::SliderInt(_TR("Count", "Количество"), &aeroVortexTubeCount, 1, 50);
        ImGui::SliderFloat(_TR("Helicity Scale", "Масштаб спиральности"), &aeroVortexHelicityScale, 0.1f, 3.0f);
        ImGui::Text("  Cores: %zu | Perf: %.2f ms | Q_norm>0.25", g_vortexCores.size(), perfVortexMs);
        if (ImGui::Button(_TR("Extract Vortex Cores", "Найти вихри"))) extractVortexCores();
    }
    ImGui::Separator();
    ImGui::TextColored(pal.textMuted, "%s", _TR("6-DoF Flight Dynamics", "Динамика полёта 6-DoF"));
    ImGui::Checkbox(_TR("Flight Mode", "Режим полета"), &aeroFlightMode);
    if (aeroFlightMode) {
        ImGui::SliderFloat(_TR("Mass (kg)", "Масса (кг)"), &aeroFlightMass, 0.1f, 10.0f, "%.2f");
        ImGui::SliderFloat(_TR("Thrust (N)", "Тяга (Н)"), &aeroFlightThrust, 0.0f, 20.0f, "%.1f");
        ImGui::SliderFloat(_TR("Inertia", "Инерция"), &aeroFlightInertia, 0.1f, 5.0f);
        ImGui::Checkbox(_TR("Auto Trim", "Авто-триммирование"), &aeroFlightAutoTrim);
        ImGui::Text("  Pos: (%.2f, %.2f, %.2f) | Vel: %.2f m/s", aeroFlightPos.x, aeroFlightPos.y, aeroFlightPos.z, aeroFlightVelocity);
        ImGui::Text("  Angles: pitch %.1f° yaw %.1f° roll %.1f°", aeroFlightAngles.x*57.29578f, aeroFlightAngles.y*57.29578f, aeroFlightAngles.z*57.29578f);
        ImGui::Text("  Alt: %.2f m | %s", aeroFlightAltitude, isFlightFlying() ? "FLYING" : g_flightState.onGround ? "ON GROUND" : "DESCENDING");
        if (ImGui::Button(_TR("Reset Flight", "Сброс полета"))) resetFlightDynamics();
        ImGui::SameLine();
        if (ImGui::Button(_TR("Launch", "Старт"))) { aeroFlightThrust = 10.0f; g_flightState.velocity.y = 2.0f; }
    }
    ImGui::Separator();
    ImGui::Text("%s:", _TR("LIC — Line Integral Convolution", "LIC — Интегральная свертка"));
    ImGui::Checkbox(_TR("Show LIC", "Показывать LIC"), &aeroShowLIC);
    if (aeroShowLIC) {
        ImGui::SliderFloat(_TR("Strength", "Сила"), &aeroLICStrength, 0.1f, 2.0f);
        ImGui::SliderInt(_TR("Steps", "Шаги"), &aeroLICSteps, 5, 100);
        ImGui::SliderFloat(_TR("LIC Opacity", "Прозрачность"), &aeroLICOpacity, 0.1f, 1.0f);
        if (ImGui::Button(_TR("Compute LIC", "Вычислить LIC"))) computeLICOnSurface();
    }
    ImGui::Separator();
    ImGui::Text("%s:", _TR("Aeroacoustics — Lighthill analogy", "Аэроакустика — аналогия Лайтхилла"));
    ImGui::Checkbox(_TR("Show Aeroacoustic", "Показывать шум"), &aeroShowAeroAcoustic);
    if (aeroShowAeroAcoustic) {
        ImGui::SliderFloat(_TR("Acoustic Opacity", "Прозрачность"), &aeroAcousticOpacity, 0.1f, 1.0f);
        ImGui::SliderFloat(_TR("Freq Scale", "Масштаб частоты"), &aeroAcousticFreq, 100.0f, 10000.0f, "%.0f Hz");
        ImGui::Text("  Sources: %zu | T_ij = ρ v_i v_j + (p-c²ρ)δ_ij", g_acousticSources.size());
        if (ImGui::Button(_TR("Compute Noise Sources", "Найти источники шума"))) computeAeroacousticSources();
    }
    ImGui::Separator();
    ImGui::Text("%s:", _TR("Streaklines & Other", "Линии окрашенного дыма и др."));
    ImGui::Checkbox(_TR("Show Streaklines", "Показывать streaklines"), &aeroShowStreaklines);
    if (aeroShowStreaklines) {
        ImGui::SliderInt(_TR("History", "История"), &aeroStreakHistory, 10, 200);
        ImGui::SliderFloat(_TR("Streak Opacity", "Прозрачность"), &aeroStreakOpacity, 0.1f, 1.0f);
        if (ImGui::Button(_TR("Clear Streaks", "Очистить"))) clearStreaklines();
    }
    ImGui::Checkbox(_TR("Show Temperature", "Показывать температуру"), &aeroShowTemperature);
}

if (uiSelectedLeaf == 7 && ImGui::CollapsingHeader(_TR("Hardware Quality Profile", "Профиль производительности"), ImGuiTreeNodeFlags_DefaultOpen)) {
    ImGui::Text("%s: %s", _TR("Active Profile", "Текущий профиль"), getPresetName(g_currentPreset));
    ImGui::TextDisabled("%s | %s: %d (%s %d) | %s: %s",
                        getLiteInfoString(),
                        _TR("Threads", "Потоки"), std::thread::hardware_concurrency(),
                        _TR("max", "макс."), getLiteMaxThreads() > 0 ? getLiteMaxThreads() : (int)std::thread::hardware_concurrency(),
                        _TR("Power", "Питание"), isBatteryPower() ? _TR("Battery", "Батарея") : _TR("AC", "Сеть"));
    ImGui::TextDisabled("%s: %s  ·  VRAM ~%.1f MB  ·  RAM ~%.1f MB  ·  FPS %.1f",
                        _TR("Detected", "Рекомендуемый"), getPresetName(detectHardwarePreset()),
                        getEstimatedVRAMUsageMB(), getEstimatedRAMUsageMB(), g_currentFPSAverage);
    ImGui::Separator();
    ImGui::TextColored(pal.textMuted, "%s", _TR("Presets", "Пресеты"));
    if (ImGui::Button(_TR("Minimal (Ultra-Lite)", "Минимальный (Ultra-Lite)"))) { applyPreset(LiteQualityPreset::Potato); }
    ImGui::SameLine();
    if (ImGui::Button(_TR("Low (Lite)", "Низкий (Lite)"))) { applyPreset(LiteQualityPreset::Low); }
    ImGui::SameLine();
    if (ImGui::Button(_TR("Medium", "Средний"))) { applyPreset(LiteQualityPreset::Medium); }
    ImGui::SameLine();
    if (ImGui::Button(_TR("Full", "Полный"))) { applyPreset(LiteQualityPreset::Full); g_isLiteMode = false; }
    ImGui::TextDisabled("%s", getPresetDescription(g_currentPreset));
    ImGui::Separator();
    ImGui::TextColored(pal.textMuted, "%s", _TR("Quality & Power Parameters", "Параметры качества и питания"));
    ImGui::SliderInt(_TR("Streamlines", "Линии тока"), &numStreamlines, 2, 32);
    ImGui::SliderInt(_TR("Steps", "Шаги"), &streamlineSteps, 20, 300);
    ImGui::SliderInt(_TR("Voxel Res", "Воксели"), &voxelResolution, 8, 64);
    ImGui::Checkbox(_TR("Power Saving", "Энергосбережение"), &g_litePowerSaving);
    ImGui::Checkbox(_TR("Battery Saver", "Экономия батареи"), &g_batterySaver);
    ImGui::Checkbox(_TR("Auto Quality Scaling", "Авто-масштабирование по FPS"), &g_autoQualityScaling);
    ImGui::SliderFloat(_TR("Target FPS", "Целевой FPS"), &g_liteTargetFPS, 10.0f, 60.0f, "%.0f");
    ImGui::SliderFloat(_TR("Max FPS", "Макс. FPS"), &maxFPS, 10.0f, 60.0f, "%.0f");
    if (ImGui::Button(_TR("Apply Lite", "Применить Lite"))) {
        applyLiteDefaults();
    }
    ImGui::SameLine();
    if (ImGui::Button(_TR("Apply Ultra-Lite", "Применить Ultra-Lite"))) {
        applyUltraLiteDefaults();
    }
    ImGui::SameLine();
    if (ImGui::Button(_TR("Auto-Detect", "Авто-определение"))) {
        detectAndApplyLiteIfNeeded();
    }
    if (ImGui::Button(_TR("Save Lite Config", "Сохранить конфиг"))) {
        saveLiteConfig("aeros-lite.ini");
    }
    ImGui::SameLine();
    if (ImGui::Button(_TR("Load Lite Config", "Загрузить конфиг"))) {
        loadLiteConfig("aeros-lite.ini");
    }
}

if (uiSelectedLeaf == 8 && ImGui::CollapsingHeader(_TR("Graphics Backend (OpenGL / Vulkan)", "Графический бэкенд (OpenGL / Vulkan)"), ImGuiTreeNodeFlags_DefaultOpen)) {
    ImGui::Text("%s: %s", _TR("Active", "Активный"), getRendererName());
    const bool vkReady = isVulkanAvailable();
    ImGui::Text("%s: %s (%s)", _TR("Vulkan", "Vulkan"),
                vkReady ? _TR("Available", "Доступен") : _TR("Unavailable", "Недоступен"),
                vulkanLoaderPresent() ? _TR("loader found", "загрузчик найден")
                                      : _TR("loader missing", "загрузчик не найден"));
    ImGui::TextDisabled("Vulkan API: %s", getVulkanVersionString().c_str());
    ImGui::Separator();
    ImGui::TextColored(pal.textMuted, "%s", _TR("Select Backend (restart required)", "Выбор бэкенда (требуется перезапуск)"));
    if (ImGui::Button(_TR("Auto (OpenGL)", "Авто (OpenGL)"))) {
        saveRendererSetting("auto");
        ImGui::OpenPopup("RestartPopup");
    }
    ImGui::SameLine();
    ImGui::BeginDisabled(!vkReady);
    if (ImGui::Button("Vulkan")) {
        saveRendererSetting("vulkan");
        ImGui::OpenPopup("RestartPopup");
    }
    ImGui::EndDisabled();
    if (!vkReady && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
        ImGui::SetTooltip("%s", getVulkanDecisionReason().c_str());
    }
    ImGui::SameLine();
    if (ImGui::Button("OpenGL 3.3")) {
        saveRendererSetting("opengl");
        ImGui::OpenPopup("RestartPopup");
    }
    if (!vkReady) {
        ImGui::SameLine();
        if (ImGui::Button(_TR("Details…", "Подробнее…")))
            ImGui::OpenPopup("VulkanNotImpl");
    }
    if (ImGui::BeginPopup("VulkanNotImpl")) {
        ImGui::TextWrapped("%s", _TR("Vulkan is unavailable in this environment:",
                                     "Vulkan недоступен в этой среде:"));
        ImGui::TextWrapped("%s", getVulkanDecisionReason().c_str());
        if (ImGui::Button(_TR("Close", "Закрыть"))) ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
    }
    if (ImGui::BeginPopup("RestartPopup")) {
        ImGui::Text("%s", _TR("Backend preference saved. Restart to apply.", "Выбор сохранён. Перезапустите приложение для применения."));
        ImGui::TextDisabled("%s: --vulkan / --opengl", _TR("CLI flags", "Ключи запуска"));
        if (ImGui::Button("OK")) ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
    }
    ImGui::Separator();
    ImGui::TextDisabled("%s", _TR("Note: FSR upscaling and frame generation are OpenGL-only.",
                                  "Примечание: FSR и генерация кадров работают только в режиме OpenGL."));
}

if (uiSelectedLeaf == 9 && ImGui::CollapsingHeader(_TR("Flow", "Поток"), ImGuiTreeNodeFlags_DefaultOpen)) {
    const char* unitItemsEn[] = { "m/s", "km/h", "mph", "kts", "ft/s" };
    const char* unitItemsRu[] = { "м/с", "км/ч", "миль/ч", "узлы", "фут/с" };
    int unitIdx = (int)speedUnit;
    if (isRussian()) {
        if (ImGui::Combo(_TR("Speed Unit", "Единица скорости"), &unitIdx, unitItemsRu, IM_ARRAYSIZE(unitItemsRu))) {
            speedUnit = (SpeedUnit)unitIdx;
        }
    } else {
        if (ImGui::Combo("Speed Unit", &unitIdx, unitItemsEn, IM_ARRAYSIZE(unitItemsEn))) {
            speedUnit = (SpeedUnit)unitIdx;
        }
    }
    float displaySpeed = speedFromMS(flowSpeed, speedUnit);
    float maxDisplay = 150.0f;
    switch (speedUnit) {
        case SPEED_MS: maxDisplay = 150.0f; break;    // до 540 км/ч (покрывает 500 км/ч = 138.89 м/с)
        case SPEED_KMH: maxDisplay = 500.0f; break;   // до 500 км/ч
        case SPEED_MPH: maxDisplay = 315.0f; break;   // ~507 км/ч
        case SPEED_KNOTS: maxDisplay = 275.0f; break; // ~509 км/ч
        case SPEED_FTS: maxDisplay = 460.0f; break;   // ~505 км/ч
        default: break;
    }
    if (ImGui::SliderFloat("##speed", &displaySpeed, 0.0f, maxDisplay, "%.2f")) {
        flowSpeed = speedToMS(displaySpeed, speedUnit);
    }
    ImGui::SameLine(); ImGui::SetNextItemWidth(80);
    if (ImGui::InputFloat("##spd", &displaySpeed, 0, 0, "%.2f")) {
        if (displaySpeed < 0) displaySpeed = 0;
        if (displaySpeed > maxDisplay) displaySpeed = maxDisplay;
        flowSpeed = speedToMS(displaySpeed, speedUnit);
    }
    ImGui::SameLine();
    ImGui::Text("%s", speedUnitShort(speedUnit));
    ImGui::Text("  = %.2f m/s | %.1f km/h | %.1f mph | %.1f kts | %.1f ft/s",
        flowSpeed,
        speedFromMS(flowSpeed, SPEED_KMH),
        speedFromMS(flowSpeed, SPEED_MPH),
        speedFromMS(flowSpeed, SPEED_KNOTS),
        speedFromMS(flowSpeed, SPEED_FTS));
    ImGui::SliderFloat(_TR("Azimuth", "Азимут"), &flowAzimuth, 0.0f, 360.0f);
    ImGui::SameLine(); ImGui::SetNextItemWidth(80);
    if (ImGui::InputFloat("##az", &flowAzimuth, 0, 0, "%.1f")) {
        while (flowAzimuth < 0) flowAzimuth += 360.0f;
        while (flowAzimuth >= 360.0f) flowAzimuth -= 360.0f;
    }
    ImGui::SliderFloat(_TR("Elevation", "Угол атаки"), &flowElevation, -90.0f, 90.0f);
    ImGui::SameLine(); ImGui::SetNextItemWidth(80);
    ImGui::InputFloat("##el", &flowElevation, 0, 0, "%.1f");
    ImGui::SliderFloat(_TR("Time Scale (slow-mo)", "Масштаб времени (слоу-мо)"), &timeScale, 0.01f, 3.0f, "%.2fx");
    {
        static const float kSlowPresets[] = { 0.05f, 0.10f, 0.25f, 0.50f, 1.0f, 2.0f };
        for (int i = 0; i < 6; ++i) {
            if (i > 0) ImGui::SameLine();
            char lbl[32];
            std::snprintf(lbl, sizeof(lbl), "%.2gx##tsFlow", kSlowPresets[i]);
            if (ImGui::SmallButton(lbl)) timeScale = kSlowPresets[i];
        }
    }
    ImGui::SliderFloat(_TR("Strouhal", "Струхаль"), &strouhal, 0.05f, 0.5f, "%.3f");
    ImGui::SliderFloat(_TR("Wake Strength", "Сила следа"), &wakeStrength, 0.0f, 2.0f);
    ImGui::SliderFloat(_TR("Wake Length", "Длина следа"), &wakeLength, 2.0f, 30.0f);
    ImGui::Checkbox(_TR("Auto Rotate (showcase)", "Авто-вращение (демо)"), &autoRotate);
    if (autoRotate) ImGui::SliderFloat(_TR("Rotate Speed", "Скорость вращения"), &aeroAutoRotateSpeed, 1.0f, 50.0f, "%.1f deg/s");
}

if (uiSelectedLeaf == 10 && ImGui::CollapsingHeader(_TR("Atmosphere (ISA)", "Атмосфера (ISA)"), ImGuiTreeNodeFlags_DefaultOpen)) {
    ImGui::Checkbox(_TR("Use Real Air Density", "Использовать реальную плотность"), &useRealDensity);
    ImGui::Text("%s", _TR("Altitude affects drag/lift via rho", "Высота влияет на сопротивление/подъемную силу через rho"));
    ImGui::SliderFloat(_TR("Altitude (m)", "Высота (м)"), &altitude, 0.0f, 20000.0f, "%.0f m");
    ImGui::SameLine(); ImGui::SetNextItemWidth(80);
    if (ImGui::InputFloat("##alt", &altitude, 0, 0, "%.0f")) {
        if (altitude < 0) altitude = 0;
        if (altitude > 80000) altitude = 80000;
    }
    if (ImGui::Button(_TR("Sea Level", "Уровень моря"))) altitude = 0.0f;
    ImGui::SameLine(); if (ImGui::Button("5 km")) altitude = 5000.0f;
    ImGui::SameLine(); if (ImGui::Button("10 km")) altitude = 10000.0f;
    ImGui::SameLine(); if (ImGui::Button("15 km")) altitude = 15000.0f;
    ImGui::Separator();
    ImGui::Text("%s: %.4f kg/m3 | Re: %.0f", _TR("Air Density", "Плотность воздуха"), airDensity, aeroReNumber);
    ImGui::Text("%s: %.0f Pa (%.2f atm)", _TR("Pressure", "Давление"), airPressure, airPressure/101325.0f);
    ImGui::Text("%s: %.1f K (%.1f C)", _TR("Temperature", "Температура"), airTemperature, airTemperature-273.15f);
    ImGui::Text("%s: %.1f m/s", _TR("Speed of Sound", "Скорость звука"), speedOfSound);
    float mach = (speedOfSound > 1e-3f) ? flowSpeed / speedOfSound : 0.0f;
    ImGui::Text("Mach: %.3f %s", mach, mach>0.8f?_TR("(compressible!)","(сжимаемый!)"):mach>0.3f?_TR("(subsonic)","(дозвуковой)"):_TR("(incompressible)","(несжимаемый)"));
    if (ImGui::TreeNode(_TR("Density Table", "Таблица плотности"))) {
        if (ImGui::BeginTable("##isaTable", 5, ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg)) {
            ImGui::TableSetupColumn("Alt (m)");
            ImGui::TableSetupColumn("rho (kg/m3)");
            ImGui::TableSetupColumn("P (hPa)");
            ImGui::TableSetupColumn("T (C)");
            ImGui::TableSetupColumn("a (m/s)");
            ImGui::TableHeadersRow();
            const int alts[] = {0, 1000, 2000, 3000, 5000, 8000, 10000, 12000, 15000, 20000};
            for (int h : alts) {
                AtmosphereParams atm = calculateAtmosphere((float)h);
                const bool cur = (fabsf((float)h - altitude) < 10.0f);
                ImGui::TableNextRow();
                ImGui::TableNextColumn();
                if (cur) ImGui::TextColored(pal.accent, "%d *", h); else ImGui::Text("%d", h);
                ImGui::TableNextColumn(); ImGui::Text("%.4f", atm.density);
                ImGui::TableNextColumn(); ImGui::Text("%.1f", atm.pressure / 100.0f);
                ImGui::TableNextColumn(); ImGui::Text("%.1f", atm.temperature - 273.15f);
                ImGui::TableNextColumn(); ImGui::Text("%.0f", atm.speedOfSound);
            }
            ImGui::EndTable();
        }
        ImGui::TreePop();
    }
    float q = 0.5f * airDensity * flowSpeed * flowSpeed;
    ImGui::Text("%s q: %.1f Pa | q*RefArea: %.1f N", _TR("Dynamic Pressure", "Динамическое давление"), q, q*aeroRefArea);
}

if (uiSelectedLeaf == 22 && ImGui::CollapsingHeader(_TR("Settings & Profiles", "Настройки и профили"), ImGuiTreeNodeFlags_DefaultOpen)) {
    ImGui::Text("%s: %d", _TR("Keys in the settings registry", "Ключей в реестре настроек"),
                settingsCount());
    ImGui::Checkbox(_TR("Save settings on exit", "Сохранять настройки при выходе"), &aeroSaveSettings);

    if (ImGui::Button(_TR("Save settings now", "Сохранить настройки сейчас"))) {
        if (saveSettings("aeros_settings.ini"))
            debugLogAction("настройки", "записано ключей %d в aeros_settings.ini", settingsCount());
        else
            DBG_WARN("не удалось записать aeros_settings.ini");
    }
    ImGui::SameLine();
    if (ImGui::Button(_TR("Reload from file", "Перечитать из файла"))) {
        if (loadSettings("aeros_settings.ini")) {
            debugLogAction("настройки", "настройки перечитаны из aeros_settings.ini");
        }
    }

    ImGui::Separator();
    ImGui::TextWrapped("%s", _TR("A profile stores the whole setup under a name: "
                                 "view, colors, effects, solvers, interface.",
                                "Профиль хранит всю настройку под именем: вид, цвета, "
                                "эффекты, решатели, интерфейс."));
    static char profName[64] = "default";
    ImGui::SetNextItemWidth(-120.0f);
    ImGui::InputText(_TR("Name##profile", "Имя##profile"), profName, sizeof(profName));
    if (ImGui::Button(_TR("Save profile", "Сохранить профиль"))) {
        if (settingsProfileSave(profName))
            debugLogAction("настройки", "профиль «%s» сохранён", profName);
        else
            DBG_WARN("профиль не сохранён: имя «%s» недопустимо (A-Z, a-z, 0-9, _-, до 40 знаков)", profName);
    }
    ImGui::SameLine();
    if (ImGui::Button(_TR("Load profile", "Загрузить профиль"))) {
        if (settingsProfileLoad(profName)) {
            debugLogAction("настройки", "профиль «%s» загружен", profName);
        } else {
            DBG_WARN("профиль «%s» не найден", profName);
        }
    }
    ImGui::SameLine();
    if (ImGui::Button(_TR("Delete profile", "Удалить профиль"))) {
        if (settingsProfileDelete(profName))
            debugLogAction("настройки", "профиль «%s» удалён", profName);
        else
            DBG_WARN("профиль «%s» удалить не удалось", profName);
    }

    const std::vector<std::string> profs = settingsProfileList();
    if (profs.empty()) {
        ImGui::TextDisabled("%s", _TR("No saved profiles yet.", "Сохранённых профилей пока нет."));
    } else {
        ImGui::Text("%s:", _TR("Saved profiles (click to pick)", "Сохранённые профили (щелчок — выбрать)"));
        for (const std::string& n : profs) {
            if (ImGui::Selectable(n.c_str(), false))
                std::snprintf(profName, sizeof(profName), "%s", n.c_str());
        }
    }

    ImGui::Separator();
    if (ImGui::Button(_TR("Reset ALL settings to defaults", "Сбросить ВСЕ настройки к стандартным"))) {
        settingsResetDefaults();
        computeStreamlines();
        debugLogAction("настройки", "все %d настроек сброшены к стандартным", settingsCount());
    }
    ImGui::TextDisabled("%s", _TR("Layout (panel sizes, workspace) is reset separately: "
                                  "View menu or the Layout node.",
                                  "Компоновка (размеры панелей, рабочее пространство) "
                                  "сбрасывается отдельно: меню «Вид» или узел «Компоновка»."));
    ImGui::TextDisabled("%s", _TR("File: aeros_settings.ini, profiles in profiles\\*.ini",
                                  "Файл: aeros_settings.ini, профили в profiles\\*.ini"));
}

if (uiSelectedLeaf == 26 && ImGui::CollapsingHeader(_TR("User Menu & Presets (Lua 5.4)", "Пользовательское меню (Lua 5.4)"), ImGuiTreeNodeFlags_DefaultOpen)) {
    ensureLuaUiInitialized();
    aerosui::LuaUIEngine& eng = luaUiEngine();
    ImGui::TextDisabled("%s: %s (reloads: %d)",
                        _TR("Script", "Скрипт"),
                        eng.scriptPath().empty() ? "embedded" : eng.scriptPath().c_str(),
                        eng.reloadCount());
    if (ImGui::Button(_TR("Reload Lua UI (Ctrl+F9)", "Перезагрузить Lua UI (Ctrl+F9)"))) {
        reloadLuaUiScript();
    }
    ImGui::SameLine();
    if (ImGui::Button(_TR("Load Embedded Default", "Встроенный шаблон"))) {
        loadEmbeddedFallbackLuaMenu();
    }
    ImGui::SameLine();
    bool autoRel = eng.autoReloadEnabled();
    if (ImGui::Checkbox(_TR("Auto-reload", "Авто-перезагрузка"), &autoRel)) {
        eng.setAutoReloadEnabled(autoRel);
    }
    ImGui::Separator();
    if (eng.hasError()) {
        ImGui::TextColored(ImVec4(1.0f, 0.35f, 0.25f, 1.0f), "%s: %s",
                           _TR("Lua error (physics unaffected)", "Ошибка Lua (физика не затронута)"),
                           eng.lastError().c_str());
    } else {
        eng.callDrawPanel();
    }
}


}

} // namespace aeros_ui_int
