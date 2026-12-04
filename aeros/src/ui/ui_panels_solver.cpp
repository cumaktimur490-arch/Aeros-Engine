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

void drawModelSolverPanels(const aeroui::ThemePalette& pal) {
(void)pal;
if (uiSelectedLeaf == 16 && ImGui::CollapsingHeader(_TR("LBM Solver (D3Q19)", "Решатель LBM (D3Q19)"), ImGuiTreeNodeFlags_DefaultOpen)) {
    const bool prevLbmUiOn = lbmParams.enabled;
    ImGui::Checkbox(_TR("Enable LBM Solver", "Включить решатель LBM"), &lbmParams.enabled);
    if (lbmParams.enabled && !prevLbmUiOn && !g_vertices.empty()) {
        lbmActivateWithPrecompute(8);
        if (showStreamlines) computeStreamlines();
        updateVertexColors();
    }
    if (lbmParams.enabled) {
        ImGui::TextColored(pal.okCol, "%s", _TR("Active — D3Q19 Navier-Stokes", "Активен — Навье-Стокс D3Q19"));
    } else {
        ImGui::TextColored(pal.textMuted, "%s", _TR("Inactive — Potential flow", "Неактивен — потенциальный поток"));
    }
    if (physClock.fixed) {
        // v1.29.0 — при фиксированном такте число шагов решётки задаёт тактовый
        // генератор (по модельному времени), поэтому этот ползунок не действует.
        // Не прячем его: он снова заработает, если такт выключить.
        ImGui::TextDisabled("%s", _TR("Steps per frame is set by the physics rate node",
                                      "Число шагов за кадр задаётся тактом физики (узел «Такт физики»)"));
        ImGui::SliderInt(_TR("Steps per Frame (inactive)", "Шагов за кадр (не действует)"),
                         &lbmParams.stepsPerFrame, 1, 50);
    } else {
        ImGui::SliderInt(_TR("Steps per Frame", "Шагов за кадр"), &lbmParams.stepsPerFrame, 1, 50);
    }
    // v1.34.0 — вязкость либо выводится из физического Re, либо задаётся вручную.
    // Раньше значение ползунка молча подставлялось, когда расчётная tau выходила
    // за предел устойчивости, а в отчёте оставался физический Re: показанное и
    // посчитанное числа не совпадали. Теперь режим виден, а рядом стоят оба Re.
    ImGui::Checkbox(_TR("Auto viscosity from Re", "Авто-вязкость из Re"), &lbmParams.autoViscosity);
    if (ImGui::IsItemDeactivatedAfterEdit()) {
        if (lbmParams.autoViscosity) lbmParams.tau = 0.6f;
    }
    if (lbmParams.autoViscosity) {
        ImGui::BeginDisabled(true);
        ImGui::SliderFloat(_TR("Tau (from Re)", "Тау (из Re)"), &lbmParams.tau, 0.51f, 1.5f, "%.4f");
        ImGui::EndDisabled();
    } else {
        ImGui::SliderFloat(_TR("Tau (relaxation)", "Тау (релаксация)"), &lbmParams.tau, 0.51f, 1.5f, "%.3f");
    }
    if (ImGui::IsItemDeactivatedAfterEdit()) {
        if (!std::isfinite(lbmParams.tau) || lbmParams.tau < 0.51f) lbmParams.tau = 0.6f;
        lbmParams.viscosity = (lbmParams.tau - 0.5f) * 0.333333f;
        // tau входит в равновесие и вязкость. Переинициализацию не делаем прямо
        // здесь (это кадр интерфейса): помечаем решатель остановленным, и
        // updateLBM() пересоздаст его на ближайшем кадре физики.
        shutdownLBM();
    }
    ImGui::TextDisabled("%s", _TR("Tau is the relaxation time; viscosity = (tau - 0.5)/3",
                                  "Тау — время релаксации; вязкость = (тау - 0.5)/3"));
    ImGui::SliderFloat(_TR("U0 (lattice speed)", "U0 (скорость решетки)"), &lbmParams.U0, 0.01f, 0.25f, "%.3f");
    // v1.34.0 — размер внешней области. Полный (1.0) — 2L/4L/2.5L; меньше —
    // быстрее, но с ростом перекрытия домена (показывается ниже).
    ImGui::SliderFloat(_TR("Domain size (2L/4L/2.5L)", "Размер домена (2L/4L/2.5L)"),
                       &lbmParams.domainPadding, 0.05f, 3.0f, "%.2f");
    if (ImGui::IsItemDeactivatedAfterEdit()) shutdownLBM();
    if (ImGui::IsItemDeactivatedAfterEdit()) {
        if (!std::isfinite(lbmParams.U0) || lbmParams.U0 < 0.01f) lbmParams.U0 = 0.1f;
    }
    ImGui::Checkbox(_TR("Smagorinsky LES Turbulence", "Турбулентность Smagorinsky LES"), &lbmParams.useTurbulence);
    if (lbmParams.useTurbulence) ImGui::SliderFloat(_TR("Smagorinsky C", "Константа Smagorinsky"), &lbmParams.smagorinskyC, 0.01f, 0.3f, "%.3f");
    ImGui::Checkbox(_TR("Adaptive Stepping", "Адаптивные шаги"), &aeroAdaptiveLBM);
    ImGui::Checkbox(_TR("Async Background LBM (keep UI smooth)", "Фоновый поток LBM (плавный интерфейс)"), &aeroAsyncLBM);
    if (lbmParams.enabled && aeroAsyncLBM) {
        ImGui::SameLine();
        ImGui::TextDisabled("[%s]", lbmIsAsyncWorkerRunning() ? _TR("Async", "Фоновый") : _TR("Sync", "Синхр."));
    }
    ImGui::Separator();
    ImGui::TextColored(pal.textMuted, "%s", _TR("Numerical Scheme & Boundaries", "Численная схема и ГУ"));
    {
        const char* colItems[] = {
            "BGK (SRT)",
            "TRT (Magic 3/16)",
            "MRT (d'Humieres 19-moment)",
            "Regularized (Hermite 2nd)"
        };
        int colIdx = lbmParams.collisionMode;
        if (colIdx < 0 || colIdx > 3) colIdx = 0;
        if (ImGui::Combo(_TR("Collision Operator", "Оператор столкновений"), &colIdx, colItems, 4)) {
            lbmParams.collisionMode = colIdx;
            if (colIdx == 1) lbmParams.useTRT = true;
            else if (colIdx == 0) lbmParams.useTRT = false;
        }
        const char* turbItems[] = {
            "Off (DNS / Laminar)",
            "Smagorinsky-Lilly + Van Driest",
            "WALE (Nicoud-Ducros 1999)"
        };
        int turbIdx = lbmParams.useTurbulence ? lbmParams.turbulenceModel : 0;
        if (turbIdx < 0 || turbIdx > 2) turbIdx = 1;
        if (ImGui::Combo(_TR("Turbulence SGS", "Подсеточная турбулентность"), &turbIdx, turbItems, 3)) {
            lbmParams.turbulenceModel = turbIdx;
            lbmParams.useTurbulence = (turbIdx != 0);
        }
        if (lbmParams.useTurbulence && lbmParams.turbulenceModel == 2) {
            ImGui::SliderFloat(_TR("WALE C_w", "Константа WALE C_w"), &lbmParams.waleC, 0.1f, 0.5f, "%.3f");
        }
        ImGui::Checkbox(_TR("Curved Wall BFL (2nd-order SDF)", "Криволинейная стенка BFL (2-й порядок SDF)"),
                        &lbmParams.useCurvedBoundary);
        ImGui::Checkbox(_TR("Wall Model (Werner-Wengle Re>1e4)", "Пристеночная модель (Werner-Wengle Re>1e4)"),
                        &lbmParams.useWallModel);
        ImGui::Checkbox(_TR("Non-Eq BCs + Sponge + Free-Slip",
                            "Неравновесные ГУ + губка + скольжение"),
                        &lbmParams.useFlagshipBoundaries);
        if (lbmParams.useFlagshipBoundaries) {
            ImGui::SliderInt(_TR("Sponge Layers", "Слоёв губки"), &lbmParams.spongeLayers, 0, 20);
            ImGui::SliderFloat(_TR("Sponge Strength", "Сила губки"), &lbmParams.spongeStrength, 0.0f, 1.5f, "%.2f");
        }
        if (ImGui::Button(_TR("Apply High-Accuracy Preset (MRT + WALE + BFL)",
                              "Пресет высокой точности (MRT + WALE + BFL)"))) {
            lbmApplyFlagshipPreset();
            if (lbmInitialized) resetLBM();
            debugLogAction("LBM", "применён пресет MRT+WALE+BFL");
        }
    }
    ImGui::Checkbox(_TR("Convective Outlet", "Конвективный выход"), &lbmParams.useConvectiveOutlet);
    ImGui::Checkbox(_TR("TRT collision (two relaxation times)", "TRT-коллизия (две частоты релаксации)"),
                    &lbmParams.useTRT);
    // v1.37.0 — тепло и плавучесть. Включение меняет постановку задачи, поэтому
    // требует переинициализации: поле температуры живёт на той же сетке.
    {
        const bool wasOn = thermalParams.enabled;
        if (ImGui::Checkbox(_TR("Thermal transport (buoyancy)", "Теплоперенос (плавучесть)"),
                            &thermalParams.enabled)) {
            if (wasOn != thermalParams.enabled) {
                if (lbmInitialized) resetLBM(); else initLBM();
                debugLogAction("тепло", "%s", thermalParams.enabled ? "включено" : "выключено");
            }
        }
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("%s", _TR("Passive scalar D3Q7: diffusion + advection by the LBM velocity.\n"
                                        "Boussinesq force F = rho g beta (T - T0) feeds back into the solver.",
                                        "Пассивный скаляр D3Q7: диффузия + перенос полем скорости LBM.\n"
                                        "Сила Буссинеска F = rho g beta (T - T0) возвращается в решатель."));
        if (thermalParams.enabled) {
            ImGui::SliderFloat(_TR("Rayleigh", "Рэлей"), &thermalParams.rayleigh, 0.0f, 1.0e7f,
                               "%.0f", ImGuiSliderFlags_Logarithmic);
            ImGui::SliderFloat(_TR("Prandtl", "Прандтль"), &thermalParams.prandtl, 0.1f, 5.0f, "%.2f");
            if (thermalReady)
                ImGui::TextDisabled("%s: T %.3f, Nu %.3f, g_lb %.2e",
                                    _TR("Thermal", "Тепло"),
                                    thermalMeanT, thermalNusselt, thermalGravityLb);
            if (ImGui::Button(_TR("Reset temperature field", "Сбросить поле температуры"))) {
                thermalResetField();
                debugLogAction("тепло", "поле температуры сброшено");
            }
        }
    }
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("%s", _TR("Second relaxation rate from the magic parameter 3/16.\n"
                                    "Measured on Poiseuille: L2 error 0.071% vs 0.163% for BGK.",
                                    "Вторая частота из «магического» параметра 3/16.\n"
                                    "Измерено на Пуазейле: L2 0.071 % против 0.163 % у BGK."));
    ImGui::SliderFloat(_TR("Inlet Turbulence", "Турбулентность на входе"), &lbmParams.inletTurbulence, 0.0f, 0.1f, "%.3f");
    {
        const bool gpuReady = (cudaLbmAvailable() != 0);
        if (!gpuReady) ImGui::BeginDisabled(true);
        if (ImGui::Checkbox(_TR("Use CUDA GPU (LBM D3Q19)", "Использовать CUDA GPU (LBM D3Q19)"), &lbmParams.useGPU)) {
            if (lbmInitialized) resetLBM();
        }
        if (gpuReady && lbmParams.useGPU) {
            ImGui::Indent(12.0f);
            if (ImGui::Checkbox(_TR("GPU FP16 Storage (2x VRAM/BW)", "Хранение GPU FP16 (2x память)"), &lbmParams.useGpuFp16)) {
                if (lbmInitialized) resetLBM();
            }
            ImGui::Checkbox(_TR("GPU+CPU Async DMA Stream", "Асинхронный DMA-поток GPU+CPU"), &lbmParams.useGpuAsyncCopy);
            ImGui::Unindent(12.0f);
        }
        if (!gpuReady) {
            ImGui::EndDisabled();
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
                ImGui::SetTooltip("%s", _TR("CUDA GPU is unavailable in this environment — running on CPU",
                                            "CUDA GPU недоступна в этой среде — расчёт идёт на CPU"));
        }
    }
    ImGui::Checkbox(_TR("Auto-stop on Cd convergence", "Авто-стоп при сходимости Cd"), &lbmParams.autoStopOnCd);
    if (lbmParams.autoStopOnCd) {
        ImGui::InputFloat(_TR("|dCd| tolerance", "Порог |dCd|"), &lbmParams.autoStopCdTol, 0.0f, 0.0f, "%.1e");
        ImGui::SliderInt(_TR("Stable ticks", "Окно (шагов)"), &lbmParams.autoStopCdWindow, 5, 100);
        ImGui::TextDisabled("|dCd| = %.2e (%s)", lbmCdLastDelta,
                            lbmCdConverged ? _TR("stopped", "остановлен") : _TR("monitoring", "контроль"));
    }
    ImGui::Checkbox(_TR("Ground (for cars)", "Земля (для авто)"), &lbmParams.useGround);
    if (lbmParams.useGround) ImGui::SliderFloat(_TR("Ground Height##lbm", "Высота земли##lbm"), &lbmParams.groundHeight, -2.0f, 2.0f, "%.2f");
    ImGui::Separator();
    ImGui::Text("LBM Grid: %dx%dx%d = %d %s", lbmNx, lbmNy, lbmNz, lbmNx*lbmNy*lbmNz, _TR("cells", "ячеек"));
    if (lbmNx*lbmNy*lbmNz > 2000000)
        ImGui::TextColored(ImVec4(1.0f, 0.75f, 0.2f, 1.0f), "%s",
                           _TR("Large domain: cost grows with cells; lower Domain size for interactive rate",
                               "Большой домен: время шага растёт с числом ячеек; уменьшите размер домена для интерактивности"));
    if (lbmBlockageRatio > 0.0f) {
        if (lbmBlockageRatio > 0.05f)
            ImGui::TextColored(ImVec4(1.0f, 0.75f, 0.2f, 1.0f), "%s: %.1f%% (>5%%)",
                               _TR("Domain blockage", "Перекрытие домена"), lbmBlockageRatio * 100.0f);
        else
            ImGui::Text("%s: %.1f%%", _TR("Domain blockage", "Перекрытие домена"), lbmBlockageRatio * 100.0f);
    }
    ImGui::Text("%s: %d | %s: %s | TKE: %.4f", _TR("Steps", "Шагов"), lbmCurrentStep, _TR("Converged", "Сходимость"), lbmConverged ? _TR("YES","ДА") : _TR("NO","НЕТ"), lbmTKE);
    ImGui::Text("Avg Rho: %.4f | Kinetic: %.6f | MaxVel LB %.3f", lbmAvgRho, lbmAvgKineticEnergy, lbmMaxVelocityLB);
    ImGui::Text("Max Vel World: %.2f m/s | Re_phys: %.1f | Re_LB: %.1f | Conv: %.2e",
                lbmMaxVelocityWorld, lbmReynolds, lbmReynoldsLB, lbmConvergence);
    ImGui::Text("Operator: %s | SGS: %s | Enstrophy: %.3e | nu_t/nu0 max: %.2f",
                lbmCollisionModeName(lbmEffectiveCollisionMode()),
                lbmTurbulenceModelName(lbmEffectiveTurbulenceModel()),
                lbmEnstrophy(), lbmMaxNuTRatio());
    if (lbmReynoldsLB > 0.0f && lbmReynolds > 0.0f &&
        (lbmReynolds / lbmReynoldsLB > 10.0f || lbmReynoldsLB / lbmReynolds > 10.0f)) {
        ImGui::TextColored(ImVec4(1.0f, 0.75f, 0.2f, 1.0f), "%s",
                           _TR("Physical Re is not resolved by this grid: the solver runs at Re_LB",
                               "Физический Re не разрешается этой сеткой: решатель считает при Re_LB"));
    }
    ImGui::Text("%s: (%.4f, %.4f, %.4f) | Time: %.1f ms", _TR("Cell Size", "Размер ячейки"), lbmCellSizeX, lbmCellSizeY, lbmCellSizeZ, lbmTimeMs);
    if (ImGui::Button(_TR("Init / Reset LBM", "Инициализация / Сброс LBM"))) {
        debugLogAction("кнопка LBM", "инициализация/сброс, сетка %dx%dx%d", lbmNx, lbmNy, lbmNz);
        shutdownLBM();
        lbmActivateWithPrecompute(8);
        if (showStreamlines) computeStreamlines();
        updateVertexColors();
    }
    ImGui::SameLine(); if (ImGui::Button(_TR("Reset Only", "Только сброс"))) {
        debugLogAction("кнопка LBM", "только сброс (шаг был %d)", lbmCurrentStep);
        resetLBM();
    }
    ImGui::SameLine(); if (ImGui::Button(_TR("Shutdown", "Отключить"))) {
        debugLogAction("кнопка LBM", "останов решателя (шаг %d)", lbmCurrentStep);
        shutdownLBM();
    }
    if (ImGui::Button("Step 10")) { stepLBMCPU(10); }
    ImGui::SameLine(); if (ImGui::Button("Step 100")) { stepLBMCPU(100); }
    ImGui::SameLine(); if (ImGui::Button("Step 500")) { stepLBMCPU(500); }
    // ИСПРАВЛЕНО: постобработка считает вихрь, Q-критерий и тензор деформации.
    // TKE она БОЛЬШЕ НЕ ТРОГАЕТ — её даёт модель Смагоринского в шаге соударений
    // (м2/с2), а прежняя надпись вводила в заблуждение.
    ImGui::SameLine(); if (ImGui::Button(_TR("Compute Vort/Q/Strain", "Вычислить вихрь/Q/деформацию"))) { computeLBMVorticityAndQ(); }

    ImGui::Separator();
    if (ImGui::CollapsingHeader(_TR("Alpha Polar Sweep (Cl / Cd vs Alpha)", "Авто-поляра (Cl / Cd от угла атаки)"))) {
        static AeroPolarConfig s_polarCfg;
        static std::string s_polarCsvMsg;
        AeroPolarState& ps = aeroPolarState();
        ImGui::BeginDisabled(ps.running);
        ImGui::InputFloat(_TR("Alpha min (deg)", "Alpha мин (град)"), &s_polarCfg.alphaMin, 1.0f, 5.0f, "%.1f");
        ImGui::InputFloat(_TR("Alpha max (deg)", "Alpha макс (град)"), &s_polarCfg.alphaMax, 1.0f, 5.0f, "%.1f");
        ImGui::InputFloat(_TR("Alpha step (deg)", "Шаг Alpha (град)"), &s_polarCfg.alphaStep, 0.5f, 2.0f, "%.1f");
        ImGui::SliderInt(_TR("Max steps / angle", "Макс. шагов / угол"), &s_polarCfg.maxStepsPerAlpha, 50, 2000);
        ImGui::Checkbox(_TR("Reset LBM per angle", "Сброс LBM на каждом угле"), &s_polarCfg.resetEachAngle);
        ImGui::EndDisabled();
        if (!ps.running) {
            if (ImGui::Button(_TR("Run Polar Sweep", "Запустить поляру"))) {
                aeroPolarStart(s_polarCfg);
                s_polarCsvMsg.clear();
                debugLogAction("поляра", "запуск от %.1f до %.1f (шаг %.1f)",
                               s_polarCfg.alphaMin, s_polarCfg.alphaMax, s_polarCfg.alphaStep);
            }
        } else {
            if (ImGui::Button(_TR("Cancel Polar", "Остановить поляру"))) {
                aeroPolarCancel();
                debugLogAction("поляра", "остановлена пользователем");
            }
            ImGui::SameLine();
            ImGui::Text("%d / %d (%s)", ps.currentIdx + 1, (int)ps.alphas.size(), ps.status.c_str());
        }
        if (!ps.points.empty()) {
            ImGui::SameLine();
            if (ImGui::Button(_TR("Export Polar CSV", "Экспорт поляры CSV"))) {
                if (exportAeroPolarCSV("aeros_polar.csv", ps.points)) {
                    s_polarCsvMsg = "aeros_polar.csv";
                    debugLogAction("экспорт", "сохранена поляра aeros_polar.csv");
                }
            }
            if (!s_polarCsvMsg.empty()) {
                ImGui::SameLine();
                ImGui::TextDisabled("%s", s_polarCsvMsg.c_str());
            }
            std::vector<float> clVals, cdVals;
            clVals.reserve(ps.points.size());
            cdVals.reserve(ps.points.size());
            for (const AeroPolarPoint& pt : ps.points) {
                clVals.push_back(pt.cl);
                cdVals.push_back(pt.cd);
            }
            ImGui::PlotLines("Cl(alpha)", clVals.data(), (int)clVals.size(), 0, nullptr, FLT_MAX, FLT_MAX, ImVec2(0, 60));
            ImGui::PlotLines("Cd(alpha)", cdVals.data(), (int)cdVals.size(), 0, nullptr, FLT_MAX, FLT_MAX, ImVec2(0, 60));
            if (ImGui::BeginTable("##polarTbl", 5, ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingStretchSame)) {
                ImGui::TableSetupColumn("Alpha");
                ImGui::TableSetupColumn("Cd");
                ImGui::TableSetupColumn("Cl");
                ImGui::TableSetupColumn("Cl/Cd");
                ImGui::TableSetupColumn("Steps");
                ImGui::TableHeadersRow();
                for (const AeroPolarPoint& pt : ps.points) {
                    ImGui::TableNextRow();
                    ImGui::TableNextColumn(); ImGui::Text("%.1f", pt.alphaDeg);
                    ImGui::TableNextColumn(); ImGui::Text("%.4f", pt.cd);
                    ImGui::TableNextColumn(); ImGui::Text("%.4f", pt.cl);
                    ImGui::TableNextColumn(); ImGui::Text("%.2f", pt.clCd);
                    ImGui::TableNextColumn(); ImGui::Text("%d%s", pt.steps, pt.converged ? "*" : "");
                }
                ImGui::EndTable();
            }
        }
    }
}

// =====================================================
// v1.29.0 — ТАКТ ФИЗИКИ: физика считается со своей частотой в Гц, а не
// «один раз на кадр», как в BeamNG.drive (там 2000 Гц физики при рендере 60 к/с).
// =====================================================
if (uiSelectedLeaf == 21 && ImGui::CollapsingHeader(_TR("Physics rate & fixed timestep",
                                                        "Такт физики и фиксированный шаг"),
                                                    ImGuiTreeNodeFlags_DefaultOpen)) {
    ImGui::TextWrapped("%s", _TR(
        "Physics ticks at a fixed rate, independent of the frame rate: the higher the Hz, the smaller "
        "the integration step and the more accurate and stable the solution. The flow field advances by "
        "SIMULATED time, so it no longer develops faster on a 144 Hz monitor than on 60 Hz.",
        "Физика тактуется с постоянной частотой, независимо от частоты кадров: чем выше Гц, тем меньше "
        "шаг интегрирования и тем точнее и устойчивее решение. Поле течёт по МОДЕЛЬНОМУ времени, поэтому "
        "обтекание больше не развивается быстрее на мониторе 144 Гц, чем на 60 Гц."));

    if (ImGui::Checkbox(_TR("Fixed physics timestep", "Фиксированный такт физики"), &physClock.fixed)) {
        physClock.reset();
        debugLogAction("такт физики", "%s", physClock.fixed
            ? "фиксированный (частота не зависит от кадров)"
            : "покадровый (частота физики = частоте кадров)");
    }
    ImGui::SameLine();
    ImGui::TextDisabled("%s", physClock.fixed ? _TR("on", "вкл") : _TR("off", "выкл"));

    ImGui::SetNextItemWidth(-1.0f);
    if (ImGui::SliderFloat(_TR("Physics rate, Hz", "Частота физики, Гц"), &physClock.hz,
                           30.0f, 2000.0f, "%.0f Hz")) {
        physClock.sanitize();
        debugLogAction("такт физики", "частота %.0f Гц", physClock.hz);
    }

    // Готовые режимы — как пресеты частоты в игровых движках
    ImGui::Text("%s", _TR("Presets:", "Готовые режимы:"));
    struct HzPreset { const char* ru; const char* en; float hz; };
    static const HzPreset kPresets[] = {
        { "60 Гц — как монитор",      "60 Hz — display rate",     60.0f   },
        { "240 Гц — точный расчёт",   "240 Hz — accurate",        240.0f  },
        { "500 Гц",                   "500 Hz",                   500.0f  },
        { "1000 Гц",                  "1000 Hz",                  1000.0f },
        { "2000 Гц — как BeamNG",     "2000 Hz — like BeamNG",    2000.0f },
    };
    for (int i = 0; i < (int)(sizeof(kPresets)/sizeof(kPresets[0])); ++i) {
        if (i > 0) ImGui::SameLine();
        const char* label = (currentLanguage == Language::Russian) ? kPresets[i].ru : kPresets[i].en;
        if (ImGui::SmallButton(label)) {
            physClock.hz = kPresets[i].hz;
            physClock.sanitize();
            debugLogAction("такт физики", "пресет %s", label);
        }
    }

    ImGui::SetNextItemWidth(-1.0f);
    if (ImGui::SliderInt(_TR("Max ticks per frame", "Предел тактов на кадр"),
                         &physClock.maxSubsteps, 1, 512)) {
        physClock.sanitize();
        debugLogAction("такт физики", "предел тактов на кадр %d", physClock.maxSubsteps);
    }
    ImGui::SameLine();
    ImGui::TextDisabled("%s", _TR("(protection against freeze after a long frame)",
                                  "(защита от «догонялок» после длинного кадра)"));
    ImGui::SetNextItemWidth(-1.0f);
    if (ImGui::SliderInt(_TR("Particle substeps per frame", "Подшагов частиц на кадр"),
                         &physClock.particleSubsteps, 1, 64)) {
        physClock.sanitize();
        debugLogAction("такт физики", "подшагов частиц на кадр %d", physClock.particleSubsteps);
    }

    ImGui::Separator();
    ImGui::Text("%s", _TR("Visualization speed (slow-motion)", "Скорость визуализации (слоу-мо)"));
    ImGui::SetNextItemWidth(-1.0f);
    if (ImGui::SliderFloat(_TR("Time Scale##clock", "Масштаб времени##clock"), &timeScale, 0.01f, 3.0f, "%.2fx")) {
        debugLogAction("такт физики", "масштаб времени %.2fx", timeScale);
    }
    {
        static const float kClockSlow[] = { 0.05f, 0.10f, 0.25f, 0.50f, 1.0f, 2.0f };
        for (int i = 0; i < 6; ++i) {
            if (i > 0) ImGui::SameLine();
            char lbl[32];
            std::snprintf(lbl, sizeof(lbl), "%.2gx##tsClk", kClockSlow[i]);
            if (ImGui::SmallButton(lbl)) {
                timeScale = kClockSlow[i];
                debugLogAction("такт физики", "слоу-мо %.2gx", timeScale);
            }
        }
    }

    ImGui::Separator();
    ImGui::Text("%s", _TR("Live measurement", "Живые измерения"));
    if (ImGui::BeginTable("##physClockTable", 2, ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg)) {
        const float lat = (lbmParams.enabled && lbmInitialized) ? lbmLatticeDtWorld() : 0.0f;
        const float stepsPerTick = (physClock.ticks > 0)
            ? (float)physClock.latticeSteps / (float)physClock.ticks : 0.0f;
        struct Row { const char* ru; const char* en; char val[64]; };
        Row rows[] = {
            { "Целевая частота тактов",        "Target tick rate",       "" },
            { "Фактическая частота",           "Achieved rate",          "" },
            { "Во сколько раз выше кадров",    "Times above frame rate", "" },
            { "Тактов физики на кадр",         "Ticks per frame",        "" },
            { "Длительность такта",            "Tick duration",          "" },
            { "Шаг решётки LBM",               "LBM lattice step",       "" },
            { "Шагов решётки на такт",         "Lattice steps per tick", "" },
            { "Всего шагов решётки",           "Total lattice steps",    "" },
            { "Подшагов частиц на кадр",       "Particle substeps",      "" },
            { "Модельное время",               "Simulated time",         "" },
            { "Темп к учтённому времени",      "Rate vs accounted time", "" },
            { "Темп к настоящим часам",        "Rate vs wall clock",     "" },
            { "Пропущено реального времени",   "Real time skipped",      "" },
        };
        std::snprintf(rows[0].val,  sizeof(rows[0].val),  "%.0f Hz", physClock.hz);
        std::snprintf(rows[1].val,  sizeof(rows[1].val),  "%.1f Hz", physClock.achievedHz);
        std::snprintf(rows[2].val,  sizeof(rows[2].val),  "%.2fx (FPS %.1f)", physClock.displayRatio,
                      deltaTime > 1e-6f ? 1.0f / deltaTime : 0.0f);
        std::snprintf(rows[3].val,  sizeof(rows[3].val),  "%d / %d", physClock.ticks, physClock.maxSubsteps);
        std::snprintf(rows[4].val,  sizeof(rows[4].val),  "%.3f ms", physClock.tickDt * 1000.0f);
        if (lat > 0.0f) std::snprintf(rows[5].val, sizeof(rows[5].val), "%.3f ms", lat * 1000.0f);
        else            std::snprintf(rows[5].val, sizeof(rows[5].val), "%s", _TR("solver off", "решатель выключен"));
        std::snprintf(rows[6].val,  sizeof(rows[6].val),  "%.3f", stepsPerTick);
        std::snprintf(rows[7].val,  sizeof(rows[7].val),  "%lld", physClock.totalLatticeSteps);
        std::snprintf(rows[8].val,  sizeof(rows[8].val),  "%d x %.3f ms", physClock.partSteps,
                      physClock.particleDt() * 1000.0f);
        std::snprintf(rows[9].val,  sizeof(rows[9].val),  "%.3f s", physClock.simTime);
        std::snprintf(rows[10].val, sizeof(rows[10].val), "%.4fx", physClock.timeScale);
        std::snprintf(rows[11].val, sizeof(rows[11].val), "%.4fx%s", physClock.wallScale,
                      physClock.saturated ? " (!)" : "");
        std::snprintf(rows[12].val, sizeof(rows[12].val), "%.3f s", physClock.droppedTime);
        const int nRows = (int)(sizeof(rows)/sizeof(rows[0]));
        for (int i = 0; i < nRows; ++i) {
            ImGui::TableNextRow();
            ImGui::TableSetColumnIndex(0);
            ImGui::Text("%s", (currentLanguage == Language::Russian) ? rows[i].ru : rows[i].en);
            ImGui::TableSetColumnIndex(1);
            if (i == 11 && physClock.saturated) ImGui::TextColored(ImVec4(1.0f, 0.6f, 0.2f, 1.0f), "%s", rows[i].val);
            else                                ImGui::Text("%s", rows[i].val);
        }
        ImGui::EndTable();
    }

    if (!physClock.fixed) {
        ImGui::TextColored(ImVec4(1.0f, 0.75f, 0.3f, 1.0f), "%s", _TR(
            "Per-frame mode: the physics rate equals the frame rate, and the solver does stepsPerFrame "
            "lattice steps per frame — the flow develops at different speeds on different machines.",
            "Покадровый режим: частота физики равна частоте кадров, а решатель делает stepsPerFrame шагов "
            "решётки за кадр — на разных машинах обтекание развивается с разной скоростью."));
    } else if (physClock.saturated) {
        ImGui::TextColored(ImVec4(1.0f, 0.6f, 0.2f, 1.0f), "%s", _TR(
            "Not keeping up: simulated time lags behind real time. Lower the rate, the grid size or the "
            "particle count — the step itself stays fixed, so the solution does not break.",
            "Не успеваем: модельное время отстаёт от реального. Уменьшите частоту, размер сетки или число "
            "частиц — сам шаг остаётся фиксированным, поэтому решение не «рвётся»."));
    } else {
        ImGui::TextColored(ImVec4(0.6f, 0.9f, 0.6f, 1.0f), "%s", _TR(
            "Keeping up: simulated time matches real time, the step is constant.",
            "Успеваем: модельное время совпадает с реальным, шаг постоянный."));
    }
    ImGui::TextWrapped("%s", _TR(
        "In this mode the adaptive stepsPerFrame tuning is disabled: it used to change the physics rate "
        "behind your back depending on the frame time.",
        "В этом режиме автоподбор stepsPerFrame отключён: раньше он менял частоту физики за спиной "
        "пользователя в зависимости от времени кадра."));
    ImGui::TextWrapped("%s", _TR(
        "Note: an explicit LBM lattice step has a fixed physical duration (cell size / velocity scale) — "
        "it cannot be shortened by raising the tick rate, only by refining the grid. The tick rate sets how "
        "often particles, flight dynamics and forces are integrated and how those lattice steps are scheduled.",
        "Важно: длительность шага решётки явного LBM фиксирована (размер ячейки / масштаб скорости) — "
        "поднять частоту тактов значит чаще интегрировать частицы, динамику полёта и силы и точнее "
        "планировать шаги решётки, но не сделать сам шаг решётки короче. Короче шаг — только мельче сетка."));
}

if (uiSelectedLeaf == 17 && ImGui::CollapsingHeader(_TR("Compute Backend & Export", "Вычисления и экспорт"), ImGuiTreeNodeFlags_DefaultOpen)) {
    // v1.25.0 — выбор бэкенда пишется в журнал действий, а причина недоступности
    // CUDA показывается прямо здесь: раньше пользователь просто не понимал,
    // почему переключение на CUDA ничего не меняет.
    if (ImGui::RadioButton("CUDA", &useCUDA, 1)) {
        debugLogAction("выбран бэкенд вычислений", "CUDA");
        if (!g_cudaProbeDone) {
            cudaProbeBackend(&g_cudaInfo);
            g_cudaProbeDone = true;
            g_cudaStatusText = g_cudaInfo.status;
            DBG_INFO("проба CUDA по запросу пользователя: %s", g_cudaStatusText.c_str());
        }
        if (!g_cudaInfo.usable)
            DBG_WARN("пользователь выбрал CUDA, но бэкенд недоступен: %s", g_cudaStatusText.c_str());
    }
    ImGui::SameLine();
    if (ImGui::RadioButton("CPU", &useCUDA, 0)) debugLogAction("выбран бэкенд вычислений", "CPU");
    if (g_cudaProbeDone && !g_cudaInfo.usable)
        ImGui::TextWrapped("CUDA недоступна: %s", g_cudaStatusText.c_str());
    if (ImGui::Button(_TR("Open Model", "Открыть модель"))) {
        debugLogAction("кнопка", "открыть модель — вызван диалог выбора файла");
        std::string p = openFileDialog();
        if (!p.empty()) {
            debugLogAction("выбрана модель", "%s", p.c_str());
            if (loadModel(p)) {
                aeroModelPath = p;   // v1.31.0 — источник геометрии для исследования
                recentfiles::add(p, recentfiles::defaultPath(), 6);
                caeSyncGeometry();
                DBG_INFO("модель загружена из UI: %s (вершин %d)", p.c_str(), modelVertexCount);
            }
            else DBG_ERROR("не удалось загрузить модель из UI: %s", p.c_str());
        } else {
            debugLogAction("диалог выбора модели", "файл не выбран");
        }
    }
    ImGui::SameLine();
    if (ImGui::Button(_TR("Screenshot BMP (F5)", "Скриншот BMP (F5)"))) {
        aeroScreenshotRequested = true;
        debugLogAction("кнопка", "скриншот BMP (запрошен)");
    }
    ImGui::SameLine();
    if (ImGui::Button(_TR("Clean 3D Shot", "Чистый 3D-кадр"))) {
        aeroCleanScreenshotRequested = true;
        debugLogAction("кнопка", "чистый 3D-скриншот без UI (запрошен)");
    }
    ImGui::SameLine();
    if (ImGui::Button(_TR("Export CSV (F6)", "Экспорт CSV (F6)"))) {
        aeroCSVExportRequested = true;
        debugLogAction("кнопка", "экспорт сил в CSV (запрошен)");
    }
    static std::string s_vtkExportMsg;
    static bool s_vtkBinary = true;
    ImGui::Checkbox(_TR("Binary Base64 VTK (compact)", "Бинарный Base64 VTK (компактный)"), &s_vtkBinary);
    if (ImGui::Button(_TR("Export VTK Field (.vti)", "Экспорт поля VTK (.vti)"))) {
        if (exportLbmVti("aeros_field.vti", s_vtkBinary)) {
            s_vtkExportMsg = s_vtkBinary ? "aeros_field.vti (binary)" : "aeros_field.vti (ascii)";
            debugLogAction("экспорт", "сохранён aeros_field.vti");
        } else {
            s_vtkExportMsg = "LBM not initialized";
        }
    }
    ImGui::SameLine();
    if (ImGui::Button(_TR("Export VTK Surface (.vtp)", "Экспорт поверхности VTK (.vtp)"))) {
        if (exportSurfaceVtp("aeros_surface.vtp", s_vtkBinary)) {
            s_vtkExportMsg = s_vtkBinary ? "aeros_surface.vtp (binary)" : "aeros_surface.vtp (ascii)";
            debugLogAction("экспорт", "сохранён aeros_surface.vtp");
        } else {
            s_vtkExportMsg = "Empty surface mesh";
        }
    }
    if (!s_vtkExportMsg.empty()) {
        ImGui::TextDisabled("VTK: %s", s_vtkExportMsg.c_str());
    }
    if (ImGui::Button(_TR("Save Settings", "Сохранить настройки"))) {
        bool settingsSaved = saveSettings("aeros_settings.ini");
        debugLogAction("кнопка", "сохранение aeros_settings.ini: %s", settingsSaved ? "успешно" : "ОШИБКА");
        if (!settingsSaved) DBG_ERROR("не удалось сохранить aeros_settings.ini");
        if (settingsSaved) ImGui::Text("%s aeros_settings.ini", _TR("Saved", "Сохранено"));
    }
    ImGui::SameLine();
    if (ImGui::Button(_TR("Load Settings", "Загрузить настройки"))) {
        debugLogAction("кнопка", "загрузка aeros_settings.ini");
        if (loadSettings("aeros_settings.ini")) {
            updateVertexColors(); computeStreamlines();
            ImGui::Text("%s", _TR("Loaded settings", "Настройки загружены"));
        }
    }
    ImGui::Separator();
    ImGui::Text("%s: F1 model, F2 pressure, F3 streamlines, F4 particles, F5 screenshot, F6 CSV, F9 debug, F10 report, Ctrl+R reset camera",
        _TR("Shortcuts", "Горячие клавиши"));
}

if (uiSelectedLeaf == 18 && ImGui::CollapsingHeader(_TR("Diagnostics & Self-Test", "Диагностика и самопроверка"), ImGuiTreeNodeFlags_DefaultOpen)) {
    ImGui::Checkbox(_TR("Enable Test Mode", "Включить тесты"), &testModeEnabled);
    ImGui::Checkbox(_TR("Continuous Validation", "Непрерывная проверка"), &testContinuous);
    int realisticPassed = 0, realisticFailed = 0;
    for (auto& r : lastTestResults) if (r.category=="Realistic") { if (r.passed) realisticPassed++; else realisticFailed++; }
    int optPassed = 0, optFailed = 0;
    for (auto& r : lastTestResults) if (r.category=="Optimization") { if (r.passed) optPassed++; else optFailed++; }
    ImGui::Text("%s: %d %s, %d %s | LBM: %d/%d | Vis: %d/%d",
        _TR("Total", "Всего"), testsPassed, _TR("passed", "пройдено"), testsFailed, _TR("failed", "провалено"),
        lbmTestsPassed, lbmTestsPassed+lbmTestsFailed, realisticPassed, realisticPassed+realisticFailed);
    ImGui::Text("  Physics: %d | Code: %d/%d | Opt: %d/%d", testsPassed - codeTestsPassed - lbmTestsPassed - optPassed - realisticPassed, codeTestsPassed, codeTestsPassed+codeTestsFailed, optPassed, optPassed+optFailed);
    if (codeTestsFailed > 0) ImGui::Text("  Code failed: %d", codeTestsFailed);
    ImGui::Text("%s: %.1f ms", _TR("Last run", "Последний запуск"), lastTestTimeMs);
    if (lastGLError != 0) ImGui::TextColored(pal.errCol, "GL Error: %s", lastGLErrorStr.c_str());
    if (testsFailed > 0) ImGui::TextColored(pal.errCol, "%s: Phys=%d Code=%d LBM=%d Vis=%d",
        _TR("FAILED", "ОШИБКИ"), testsFailed - codeTestsFailed - lbmTestsFailed - realisticFailed - optFailed, codeTestsFailed, lbmTestsFailed, realisticFailed);
    else if (testsPassed > 0) ImGui::TextColored(pal.okCol, "%s", _TR("All checks passed", "Все проверки пройдены"));

    if (ImGui::Button(_TR("Run All Tests", "Запустить все тесты"))) {
        debugLogAction("кнопка", "запуск всех тестов");
        runAllTests();
        DBG_INFO("тесты выполнены: пройдено %d, провалено %d", testsPassed, testsFailed);
    }
    ImGui::SameLine(); if (ImGui::Button(_TR("Physics Only", "Только физика"))) { lastTestResults.clear(); testLog.clear(); testsPassed=0; testsFailed=0; codeTestsPassed=0; codeTestsFailed=0; runPhysicsTests(); }
    ImGui::SameLine(); if (ImGui::Button(_TR("Code Only", "Только код"))) { lastTestResults.clear(); testLog.clear(); testsPassed=0; testsFailed=0; codeTestsPassed=0; codeTestsFailed=0; runCodeTests(); }
    if (ImGui::Button(_TR("LBM Only", "Только LBM"))) { lastTestResults.clear(); testLog.clear(); testsPassed=0; testsFailed=0; runLBMTests(); }
    ImGui::SameLine(); if (ImGui::Button(_TR("Vis Only", "Только визуализация"))) { lastTestResults.clear(); testLog.clear(); testsPassed=0; testsFailed=0; runRealisticTests(); }
    ImGui::SameLine(); if (ImGui::Button(_TR("Opt Only", "Только оптимизация"))) { lastTestResults.clear(); testLog.clear(); testsPassed=0; testsFailed=0; runOptimizationTests(); }
    if (ImGui::Button(_TR("Clear Log", "Очистить лог"))) {
        testLog.clear(); lastTestResults.clear(); testsPassed=0; testsFailed=0; codeTestsPassed=0; codeTestsFailed=0; lbmTestsPassed=0; lbmTestsFailed=0; lastGLError=0; lastGLErrorStr.clear();
    }

    if (!lastTestResults.empty()) {
        ImGui::Separator();
        auto drawCat = [&](const char* catName, const char* labelEn, const char* labelRu) {
            int pass=0, fail=0;
            for (auto& r : lastTestResults) if (r.category==catName) { if (r.passed) pass++; else fail++; }
            if (pass+fail>0) {
                std::string title = std::string(_TR(labelEn, labelRu)) + " (" + std::to_string(pass) + "/" + std::to_string(pass+fail) + ")";
                if (ImGui::TreeNode(title.c_str())) {
                    for (auto& r : lastTestResults) if (r.category==catName) {
                        ImVec4 col = r.passed ? pal.okCol : pal.errCol;
                        ImGui::TextColored(col, "%s: %s", r.name.c_str(), r.passed ? _TR("PASS","ПРОЙДЕН") : _TR("FAIL","ПРОВАЛ"));
                        if (!r.message.empty() && r.message != "OK" && r.message != "FAILED") {
                            ImGui::SameLine(); ImGui::Text(" - %s", r.message.c_str());
                        }
                    }
                    ImGui::TreePop();
                }
            }
        };
        drawCat("Physics", "Physics Tests", "Тесты Физики");
        drawCat("Code", "Code Tests", "Тесты Кода");
        drawCat("LBM", "LBM Tests", "Тесты LBM");
        drawCat("Optimization", "Optimization", "Оптимизация");
        drawCat("Realistic", "Aerodynamic Vis", "Аэродинамика");
    }

    if (!testLog.empty()) {
        ImGui::Separator();
        ImGui::Text("%s:", _TR("Test Log", "Лог тестов"));
        ImGui::BeginChild("TestLog", ImVec2(0, 250), true);
        ImGui::TextUnformatted(testLog.c_str());
        ImGui::EndChild();
    }

    ImGui::Separator();
    ImGui::Text("%s:", _TR("Frame Validation (real-time)", "Проверка кадра (реальное время)"));
    bool hasNaN = false;
    if (!std::isfinite(flowSpeed) || !std::isfinite(altitude) || !std::isfinite(airDensity)) hasNaN = true;
    if (!std::isfinite(liftMagnitude) || !std::isfinite(dragMagnitude)) hasNaN = true;
    if (!std::isfinite(deltaTime) || !std::isfinite(maxDim)) hasNaN = true;
    if (!std::isfinite(aeroRefArea)) hasNaN = true;
    if (hasNaN) ImGui::TextColored(pal.errCol, "%s", _TR("NaN/Inf detected in globals!", "Обнаружен NaN/Inf в глобальных!"));
    else ImGui::TextColored(pal.okCol, "%s", _TR("No NaN in globals", "Нет NaN в глобальных"));

    bool bufOk = true;
    if (!g_distanceField.empty() && (int)g_distanceField.size() != g_voxNx*g_voxNy*g_voxNz) bufOk = false;
    if (g_vertices.size() != g_normals.size()) bufOk = false;
    if (!bufOk) ImGui::TextColored(pal.errCol, "%s", _TR("Buffer integrity issue!", "Проблема с буферами!"));
    else ImGui::TextColored(pal.okCol, "%s", _TR("Buffers OK", "Буферы ОК"));

    float vinf = sqrtf(flowParams.vx*flowParams.vx + flowParams.vy*flowParams.vy + flowParams.vz*flowParams.vz);
    ImGui::Text("Vinf: %.3f m/s (%.1f km/h) | dt=%.4f | Re=%.0f", vinf, vinf*3.6f, deltaTime, aeroReNumber);
    ImGui::Text("Flow: (%.2f, %.2f, %.2f) cs=(%.3f,%.3f,%.3f)", flowParams.vx, flowParams.vy, flowParams.vz, flowParams.cellSizeX, flowParams.cellSizeY, flowParams.cellSizeZ);
    ImGui::Text("Center: (%.2f, %.2f, %.2f) maxDim %.2f | RefArea %.3f", center.x, center.y, center.z, maxDim, aeroRefArea);
    ImGui::Text("Camera: pos(%.1f,%.1f,%.1f) front(%.2f,%.2f,%.2f) fov %.1f", cameraPos.x, cameraPos.y, cameraPos.z, cameraFront.x, cameraFront.y, cameraFront.z, fov);
    if (!g_distanceField.empty()) {
        float minD = 1e9f, maxD = -1e9f;
        int finiteCount = 0;
        for (float d : g_distanceField) if (std::isfinite(d)) { if (d < minD) minD = d; if (d > maxD) maxD = d; finiteCount++; }
        ImGui::Text("SDF: [%.2f, %.2f] %d/%d finite | Mem %.1f MB", minD, maxD, finiteCount, (int)g_distanceField.size(),
            (float)(g_distanceField.size() * 4) / (1024.0f * 1024.0f));
    }
    ImGui::Text("Streamlines: %d verts | VAOs: M%d S%d B%d G%d",
        streamlineVertexCount,
        modelVAO!=0, streamlineVAO!=0, bboxVAO!=0, groundVAO!=0);
}

    // ============================================================
    // v1.25.0 — Отладка и журнал: всё, что нужно, чтобы прислать
    // разработчику диагностику и понять, почему не работает CUDA.
    // ============================================================
    if (uiSelectedLeaf == 19) drawTimelapsePanel();

    if (uiSelectedLeaf == 23 && ImGui::CollapsingHeader(_TR("Two-Stage Physics: Pre-Simulation & Behavior Account",
                                                            "Двухэтапная физика: предсимуляция и отчёт поведения"),
                                                        ImGuiTreeNodeFlags_DefaultOpen)) {
        PhysSimConfig& cfg = physSimConfig();
        const bool running = physSimIsRunning();
        const PhysSimStage st = physSimStage();

        ImGui::TextWrapped("%s", _TR(
            "Stage 1 pre-calculates the C++17 LBM (+Thermal) simulation in the background. "
            "Stage 2 lets you scrub 3D snapshots in time and inspect the full physical behavior report.",
            "Этап 1 предрассчитывает физику C++17 LBM (+Thermal) в фоне. "
            "Этап 2 позволяет просматривать 3D-снимки во времени и изучать подробный отчёт о поведении системы."));
        ImGui::Separator();

        ImGui::BeginDisabled(running);
        ImGui::SliderInt(_TR("Pre-sim Steps", "Шагов предсимуляции"), &cfg.targetSteps, 100, 10000);
        ImGui::SliderInt(_TR("Metrics Every N Steps", "Сэмпл сил каждые N шагов"), &cfg.metricsEvery, 1, 50);
        ImGui::SliderInt(_TR("3D Snapshot Every N Steps", "3D-снимок каждые N шагов"), &cfg.snapshotEvery, 5, 250);
        ImGui::SliderInt(_TR("Snapshot Grid Res", "Разрешение снимка"), &cfg.snapshotRes, 8, 32);
        ImGui::Checkbox(_TR("High-Accuracy Preset (MRT+WALE+BFL)", "Пресет точности (MRT+WALE+BFL)"), &cfg.flagshipMode);
        ImGui::Checkbox(_TR("Reset Solver Before Run", "Сбросить решатель перед стартом"), &cfg.resetBeforeRun);
        ImGui::Checkbox(_TR("Auto-Analyze & Export (.md/.csv/.json)", "Автоанализ и экспорт (.md/.csv/.json)"), &cfg.autoExport);
        ImGui::EndDisabled();

        if (!running) {
            const bool hasModel = !g_vertices.empty();
            ImGui::BeginDisabled(!hasModel);
            if (ImGui::Button(_TR("Stage 1: Run Pre-Simulation", "Этап 1: Запустить предсимуляцию"))) {
                physSimStartAsync(cfg);
                debugLogAction("предсимуляция", "запущен расчёт %d шагов", cfg.targetSteps);
            }
            ImGui::EndDisabled();
            if (!hasModel) {
                ImGui::SameLine();
                ImGui::TextDisabled("%s", _TR("(load a model first)", "(сначала загрузите модель)"));
            }
        } else {
            if (ImGui::Button(_TR("Cancel Pre-Simulation", "Отменить предсимуляцию"))) {
                physSimCancel();
            }
        }

        ImGui::ProgressBar(physSimProgress(), ImVec2(-1.0f, 0.0f));
        ImGui::Text("%s: %s | %d / %d (%.1f s, %.1f MLUPS)",
                    _TR("Status", "Статус"),
                    physSimStatusText().c_str(),
                    physSimCurrentStepDone(),
                    physSimTargetSteps(),
                    physSimElapsedSec(),
                    physSimCurrentMLUPS());

        const int snapN = physSimSnapshotCount();
        if (st == PhysSimStage::InspectReady || snapN > 0) {
            ImGui::Separator();
            ImGui::TextColored(ImVec4(0.3f, 1.0f, 0.6f, 1.0f), "%s",
                               _TR("Stage 2: Post-Simulation Inspection & Behavior Account",
                                   "Этап 2: Постинспекция и хроника физического поведения"));

            static int s_uiSnapIdx = 0;
            static int s_lastSnapCount = -1;
            static bool s_uiPlaying = false;
            static double s_lastPlayT = 0.0;
            if (snapN != s_lastSnapCount) {
                s_lastSnapCount = snapN;
                int active = physSimActiveSnapshotIndex();
                if (active >= 0 && active < snapN) s_uiSnapIdx = active;
                else s_uiSnapIdx = std::max(0, snapN - 1);
                s_uiPlaying = false;
            }
            if (s_uiSnapIdx >= snapN) s_uiSnapIdx = snapN - 1;
            if (s_uiSnapIdx < 0) s_uiSnapIdx = 0;

            if (snapN > 0) {
                bool applyNow = false;
                if (ImGui::SliderInt(_TR("Timeline Snapshot", "Снимок на шкале времени"), &s_uiSnapIdx, 0, snapN - 1)) {
                    applyNow = true;
                }
                if (ImGui::Button(_TR("Prev", "Назад"))) {
                    s_uiSnapIdx = std::max(0, s_uiSnapIdx - 1);
                    applyNow = true;
                }
                ImGui::SameLine();
                if (ImGui::Button(s_uiPlaying ? _TR("Pause", "Пауза") : _TR("Play Timeline", "Воспроизвести"))) {
                    s_uiPlaying = !s_uiPlaying;
                    s_lastPlayT = ImGui::GetTime();
                }
                ImGui::SameLine();
                if (ImGui::Button(_TR("Next", "Вперёд"))) {
                    s_uiSnapIdx = std::min(snapN - 1, s_uiSnapIdx + 1);
                    applyNow = true;
                }
                ImGui::SameLine();
                if (ImGui::Button(_TR("Resume Live Flow", "Живой расчёт"))) {
                    s_uiPlaying = false;
                    physSimClear();
                    initLBM();
                }
                if (s_uiPlaying && snapN > 1) {
                    double nowT = ImGui::GetTime();
                    if (nowT - s_lastPlayT >= 0.12) {
                        s_lastPlayT = nowT;
                        s_uiSnapIdx = (s_uiSnapIdx + 1) % snapN;
                        applyNow = true;
                    }
                }
                if (applyNow) {
                    if (physSimApplySnapshotToWorld(s_uiSnapIdx)) {
                        if (showPressure) updateVertexColors();
                        updateLiftDragArrows();
                    }
                }

                PhysSimSnapshot sn;
                if (physSimGetSnapshot(s_uiSnapIdx, &sn)) {
                    ImGui::Text("Step %d (t=%.4f s) | Drag=%.3f N (Cd=%.4f) | Lift=%.3f N (Cl=%.4f)",
                                sn.step, sn.timePhys, sn.dragN, sn.cd, sn.liftN, sn.cl);
                    ImGui::Text("Cp=[%.2f, %.2f] | Max Vort=%.2f | Max Q=%.2f",
                                sn.cpMin, sn.cpMax, sn.maxVorticity, sn.maxQCrit);
                }
            }

            if (ImGui::Button(_TR("Re-Analyze Behavior", "Переанализировать поведение"))) {
                physSimAnalyzeBehavior();
            }
            ImGui::SameLine();
            if (ImGui::Button(_TR("Export .md / .csv / .json", "Экспорт .md / .csv / .json"))) {
                physSimExportAll(cfg.outputDir, cfg.runTag);
            }

            const PhysBehaviorReport& rep = physSimReport();
            if (rep.valid) {
                ImGui::Separator();
                ImVec4 regimeCol(0.3f, 0.9f, 1.0f, 1.0f);
                if (rep.regime == PhysFlowRegime::SteadyLaminar) regimeCol = ImVec4(0.3f, 1.0f, 0.5f, 1.0f);
                else if (rep.regime == PhysFlowRegime::UnstableDiverged) regimeCol = ImVec4(1.0f, 0.3f, 0.3f, 1.0f);
                else if (rep.regime == PhysFlowRegime::TransitionalDeveloping ||
                         rep.regime == PhysFlowRegime::TurbulentUnsteady) regimeCol = ImVec4(1.0f, 0.8f, 0.25f, 1.0f);

                ImGui::TextColored(regimeCol, "%s: %s",
                                   _TR("Behavior Summary — Flow Regime", "Сводка поведения — режим течения"),
                                   rep.regimeName.c_str());
                ImGui::TextWrapped("%s", rep.regimeReason.c_str());

                if (ImGui::BeginTable("##physSummaryKPI", 2, ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg)) {
                    auto row = [](const char* k, const char* fmt, ...) {
                        char buf[128];
                        va_list ap;
                        va_start(ap, fmt);
                        std::vsnprintf(buf, sizeof(buf), fmt, ap);
                        va_end(ap);
                        ImGui::TableNextRow();
                        ImGui::TableSetColumnIndex(0); ImGui::TextUnformatted(k);
                        ImGui::TableSetColumnIndex(1); ImGui::TextUnformatted(buf);
                    };
                    row(_TR("Solver & Grid", "Решатель и сетка"), "%s | %s | %dx%dx%d (%.1f MLUPS)",
                        rep.collisionName.c_str(), rep.turbulenceName.c_str(),
                        rep.gridNx, rep.gridNy, rep.gridNz, rep.achievedMLUPS);
                    row("Cd (mean +/- std)", "%.4f +/- %.4f", rep.cdMean, rep.cdStd);
                    row("Cl (mean +/- std)", "%.4f +/- %.4f", rep.clMean, rep.clStd);
                    row("L / D", "%.3f", rep.ldMean);
                    if (rep.hasDominantShedding) {
                        row(_TR("Vortex Shedding", "Срыв вихрей"), "f = %.2f Hz | St = %.3f (%.1fx)",
                            rep.dominantFreqHz, rep.strouhalNumber, rep.spectralProminence);
                    }
                    row(_TR("Mass Drift / Max Ma_LB", "Дрейф массы / Max Ma_LB"), "%.2e / %.3f",
                        rep.massDriftRel, rep.maxMachLB);
                    row(_TR("Peak nu_t/nu0", "Пик nu_t/nu0"), "%.2f", rep.peakNuTRatio);
                    ImGui::EndTable();
                }

                ImGui::Text("%s:", _TR("Wake velocity deficit", "Дефицит скорости в следе"));
                ImGui::ProgressBar(glm::clamp(rep.finalWakeDeficit1L, 0.0f, 1.0f), ImVec2(-1, 0),
                                   "1L");
                ImGui::ProgressBar(glm::clamp(rep.finalWakeDeficit2L, 0.0f, 1.0f), ImVec2(-1, 0),
                                   "2L");
                ImGui::ProgressBar(glm::clamp(rep.finalWakeDeficit4L, 0.0f, 1.0f), ImVec2(-1, 0),
                                   "4L");

                const auto& samples = physSimSamples();
                if (samples.size() >= 2) {
                    std::vector<float> cdPlot, clPlot;
                    cdPlot.reserve(samples.size());
                    clPlot.reserve(samples.size());
                    for (const auto& sm : samples) {
                        cdPlot.push_back(sm.cd);
                        clPlot.push_back(sm.cl);
                    }
                    ImGui::PlotLines("Cd(t)", cdPlot.data(), (int)cdPlot.size(), 0, nullptr,
                                     FLT_MAX, FLT_MAX, ImVec2(-1.0f, 64.0f));
                    ImGui::PlotLines("Cl(t)", clPlot.data(), (int)clPlot.size(), 0, nullptr,
                                     FLT_MAX, FLT_MAX, ImVec2(-1.0f, 64.0f));
                }

                if (ImGui::TreeNode(_TR("Chronological Behavior Events", "Хронология событий поведения"))) {
                    for (const auto& ev : rep.events) {
                        ImGui::BulletText("[Step %d, %.4fs] %s: %s",
                                          ev.step, ev.timePhys, ev.title.c_str(), ev.detail.c_str());
                    }
                    ImGui::TreePop();
                }
                if (ImGui::TreeNode(_TR("Full Narrative Report (.md)", "Полный текстовый отчёт (.md)"))) {
                    ImGui::BeginChild("PhysReportScroll", ImVec2(0, 220), true);
                    ImGui::TextUnformatted(rep.markdownNarrative.c_str());
                    ImGui::EndChild();
                    ImGui::TreePop();
                }
            }
            if (!physSimLastMdPath().empty()) {
                ImGui::TextDisabled("MD: %s", physSimLastMdPath().c_str());
                ImGui::TextDisabled("CSV: %s", physSimLastCsvPath().c_str());
                ImGui::TextDisabled("JSON: %s", physSimLastJsonPath().c_str());
            }
        }
    }

    if (uiSelectedLeaf == 20 && ImGui::CollapsingHeader(_TR("Debug Journal", "Журнал отладки"), ImGuiTreeNodeFlags_DefaultOpen)) {
        ImGui::Text("%s", _TR("F9 — debug mode on/off, F10 — save report",
                              "F9 — включить/выключить отладку, F10 — сохранить отчёт"));

        bool dbgOn = debugLogEnabled();
        if (ImGui::Checkbox(_TR("Debug mode (event journal)", "Режим отладки (журнал событий)"), &dbgOn))
            debugLogSetEnabled(dbgOn);

        bool actOn = debugLogActionsEnabled();
        if (ImGui::Checkbox(_TR("Journal of all actions", "Журнал всех действий"), &actOn)) {
            debugLogSetActions(actOn);
            DBG_INFO("журнал действий %s", actOn ? "включён" : "выключен");
        }

        bool physOn = debugLogPhysicsEnabled();
        if (ImGui::Checkbox(_TR("Physics journal (physics.csv)", "Журнал физики (physics.csv)"), &physOn))
            debugLogSetPhysics(physOn);

        bool ovlOn = debugLogOverlayEnabled();
        if (ImGui::Checkbox(_TR("Show journal on screen", "Показывать журнал поверх сцены"), &ovlOn))
            debugLogSetOverlay(ovlOn);

        if (ImGui::SliderInt(_TR("Physics row every N frames", "Строка физики каждый N-й кадр"),
                             &g_debugPhysicsEveryNFrames, 1, 60))
            debugLogAction("изменён шаг журнала физики", "каждый %d кадр", g_debugPhysicsEveryNFrames);

        ImGui::Separator();
        ImGui::Text("%s", _TR("Compute backend (CUDA)", "Бэкенд вычислений (CUDA)"));
        if (g_cudaProbeDone) {
            ImVec4 col = g_cudaInfo.usable ? ImVec4(0.3f, 1.0f, 0.3f, 1.0f) : ImVec4(1.0f, 0.7f, 0.2f, 1.0f);
            ImGui::TextColored(col, "%s", g_cudaStatusText.empty() ? "(нет данных)" : g_cudaStatusText.c_str());
            ImGui::Text("%s: %d | %s: %s | compute %d.%d",
                        _TR("Devices", "Устройств"), g_cudaInfo.deviceCount,
                        _TR("GPU", "GPU"), g_cudaInfo.deviceName[0] ? g_cudaInfo.deviceName : "?",
                        g_cudaInfo.ccMajor, g_cudaInfo.ccMinor);
            ImGui::Text("%s: %s | %s: %s",
                        _TR("Build", "Сборка"), g_cudaInfo.compiledWithCuda ? "nvcc (CUDA)" : "CPU_ONLY",
                        _TR("Selected", "Выбран"), useCUDA ? "CUDA" : "CPU");
            if (g_debugCudaFallbacks > 0)
                ImGui::TextColored(ImVec4(1, 0.4f, 0.2f, 1), "%s: %d",
                                   _TR("GPU->CPU fallbacks", "Откатов GPU на CPU"), g_debugCudaFallbacks);
        } else {
            ImGui::Text("%s", _TR("CUDA not probed yet", "Проба CUDA ещё не выполнялась"));
        }
        if (ImGui::Button(_TR("Re-check CUDA", "Перепроверить CUDA"))) {
            cudaProbeBackend(&g_cudaInfo);
            g_cudaProbeDone = true;
            g_cudaStatusText = g_cudaInfo.status;
            debugLogAction("перепроверка CUDA", "%s", g_cudaStatusText.c_str());
            DBG_INFO("перепроверка CUDA: %s", g_cudaStatusText.c_str());
            if (!g_cudaInfo.usable && useCUDA) {
                useCUDA = 0;
                DBG_WARN("CUDA недоступна — переключено на CPU-бэкенд");
            }
        }
        ImGui::SameLine();
        if (ImGui::Button(_TR("Save debug report (F10)", "Сохранить отчёт (F10)"))) {
            g_lastDebugReportPath = debugLogSaveReport();
            debugLogAction("сохранён отладочный отчёт", "%s",
                           g_lastDebugReportPath.empty() ? "ОШИБКА записи" : g_lastDebugReportPath.c_str());
        }
        if (!g_lastDebugReportPath.empty()) {
            ImGui::TextWrapped("%s: %s", _TR("Report saved to", "Отчёт сохранён"), g_lastDebugReportPath.c_str());
            ImGui::TextWrapped("%s", _TR("Send this file to the developer with a description of the problem.",
                                         "Пришлите этот файл разработчику вместе с описанием проблемы."));
        }
        ImGui::TextWrapped("%s: %s", _TR("Journal file", "Файл журнала"),
                           debugLogFilePath().empty() ? "(не открыт)" : debugLogFilePath().c_str());
        if (debugLogPhysicsEnabled())
            ImGui::TextWrapped("%s: %s", _TR("Physics journal", "Журнал физики"), debugLogPhysicsFilePath().c_str());
        ImGui::Text("%s: %lld | %s: %d", _TR("Records", "Записей"), debugLogTotalCount(),
                    _TR("Errors", "Ошибок"), debugLogErrorCount());

        ImGui::Separator();
        ImGui::Text("%s", _TR("Last journal entries", "Последние записи журнала"));
        int shown = debugLogRecentCount();
        if (shown > 12) shown = 12;
        for (int i = shown - 1; i >= 0; --i)
            ImGui::TextUnformatted(debugLogRecent(i).c_str());
    }

}

} // namespace aeros_ui_int
