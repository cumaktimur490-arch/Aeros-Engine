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

// Сводка результатов — используется и в дереве исследования, и во вкладке «Результаты».
void caeDrawResultsSummary(const StudyProject& pr, const StudyUnits& u) {
    const StudyResults& r = pr.results;
    const aeroui::ThemePalette& pal = aeroui::themePalette(uiTheme);
    ImGui::TextUnformatted(_TR("Results", "Результаты"));
    ImGui::Text("%s: %s", _TR("Status", "Статус"), studyStatusName(r.status));
    if (!r.valid) {
        ImGui::TextDisabled("%s", _TR("no results — run the solver", "результатов нет — выполните расчёт"));
        return;
    }
    char b[288];
    std::snprintf(b, sizeof(b), "%s: %d, %s: %d, %s: %d", _TR("elements", "элементов"), r.elements,
                  _TR("nodes", "узлов"), r.nodes, _TR("DOFs", "степеней свободы"), r.dofs);
    ImGui::TextUnformatted(b);
    std::snprintf(b, sizeof(b), "%s: %d, %s: %.3e, %s: %.1f %s",
                  _TR("iterations", "итераций"), r.iterations,
                  _TR("residual", "невязка"), r.finalResidual,
                  _TR("time", "время"), r.solveTimeMs, _TR("ms", "мс"));
    ImGui::TextUnformatted(b);
    ImGui::Separator();
    if (r.analysis == StudyAnalysis::LinearStatic) {
        caeTextSI(_TR("Max displacement |u|", "Макс. перемещение |u|"), r.maxDisplacement, u.length, unitNameLength(pr.units));
        caeTextSI(_TR("Max von Mises stress", "Макс. напряжение фон Мизеса"), r.maxVonMises, u.stress, unitNameStress(pr.units));
        caeTextSI(_TR("Yield strength", "Предел текучести"), pr.material().yieldStrength, u.stress, unitNameStress(pr.units));
        if (pr.material().yieldStrength > 0.0 && r.maxVonMises > 0.0) {
            const double sf = pr.material().yieldStrength / r.maxVonMises;
            std::snprintf(b, sizeof(b), "%s: %.3f", _TR("Safety factor (yield/vonMises)", "Запас (текучесть/фон Мизес)"), sf);
            ImGui::TextColored(sf < 1.0 ? pal.errCol : pal.okCol, "%s", b);
            if (sf < 1.0)
                ImGui::TextWrapped("%s", _TR("von Mises exceeds the yield strength: the LINEAR solution is not valid "
                                             "there, a nonlinear analysis is required.",
                                             "Напряжение фон Мизеса превышает предел текучести: ЛИНЕЙНОЕ решение в этой "
                                             "зоне недействительно, нужен нелинейный расчёт."));
        }
        caeTextSI(_TR("Applied load resultant", "Сумма приложенных сил"), r.appliedLoadSum, u.force, unitNameForce(pr.units));
        caeTextSI(_TR("Reaction resultant", "Сумма реакций"), r.reactionResultant, u.force, unitNameForce(pr.units));
        caeTextSI(_TR("Strain energy", "Энергия деформации"), r.strainEnergy, u.energy, unitNameEnergy(pr.units));
        if (r.appliedLoadSum > 0.0) {
            const double err = std::fabs(r.reactionResultant - r.appliedLoadSum) / r.appliedLoadSum * 100.0;
            std::snprintf(b, sizeof(b), "%s: %.3f %%", _TR("Equilibrium check |R|-|F| / |F|", "Проверка равновесия |R|-|F| / |F|"), err);
            ImGui::TextColored(err > 2.0 ? pal.warnCol : pal.textMuted, "%s", b);
        }
    } else if (r.analysis == StudyAnalysis::Modal) {
        ImGui::Text("%s: %zu", _TR("Natural modes computed", "Найдено собственных форм"), r.modalFrequenciesHz.size());
        StudyResults& rMut = studyProject().results;
        for (size_t m = 0; m < r.modalFrequenciesHz.size(); ++m) {
            char mb[96];
            std::snprintf(mb, sizeof(mb), "%s %zu: %.4f Гц",
                          _TR("Mode", "Мода"), m + 1, r.modalFrequenciesHz[m]);
            const bool active = (r.activeModalMode == (int)m);
            if (ImGui::Selectable(mb, active)) {
                rMut.activeModalMode = (int)m;
                if (m < rMut.modalModeUx.size()) {
                    rMut.ux = rMut.modalModeUx[m];
                    rMut.uy = rMut.modalModeUy[m];
                    rMut.uz = rMut.modalModeUz[m];
                    caeView().field = ResultFieldId::DisplacementMag;
                    caeApplyFieldToGeometry();
                }
            }
        }
    } else {
        caeTextSI(_TR("Min temperature", "Мин. температура"), r.minTemperature, u.temp, unitNameTemp(pr.units));
        caeTextSI(_TR("Max temperature", "Макс. температура"), r.maxTemperature, u.temp, unitNameTemp(pr.units));
        caeTextSI(_TR("Max heat flux", "Макс. тепловой поток"), r.maxHeatFlux, u.heatFlux, unitNameHeatFlux(pr.units));
        caeTextSI(_TR("Total heat rate", "Суммарный поток"), r.totalHeatRate, u.power, unitNamePower(pr.units));
    }
    if (!r.errorMessage.empty())
        ImGui::TextColored(pal.errCol, "%s", r.errorMessage.c_str());
    if (!r.warnings.empty()) {
        ImGui::Separator();
        ImGui::TextUnformatted(_TR("Solver warnings", "Предупреждения решателя"));
        for (const std::string& w : r.warnings)
            ImGui::TextColored(pal.warnCol, "* %s", w.c_str());
    }
}

// -----------------------------------------------------
// Рабочее пространство «Результаты»: дерево полей и панели легенды/пробы/срезов.
// -----------------------------------------------------
void caeDrawResultsTree() {
    StudyProject& pr = studyProject();
    CaeViewState& v = caeView();
    const ImGuiTreeNodeFlags gf = ImGuiTreeNodeFlags_DefaultOpen | ImGuiTreeNodeFlags_SpanAvailWidth;

    if (ImGui::TreeNodeEx(_TR("Field", "Поле"), gf)) {
        size_t cnt = 0;
        const ResultFieldInfo* tab = resultFieldTable(&cnt);
        for (size_t i = 0; i < cnt; ++i) {
            if (!resultFieldAvailable(pr.results, tab[i].id)) continue;
            const int sel = CAE_RES_FIELD_BASE + (int)i;
            uiDockStateDot(v.field == tab[i].id ? 4 : 1);
            ImGui::PushID((int)i);
            if (ImGui::Selectable(tab[i].name, v.studySel == sel && v.field == tab[i].id,
                                  ImGuiSelectableFlags_None, ImVec2(0.0f, 0.0f))) {
                v.field = tab[i].id;
                v.studySel = sel;
                v.resultSel = 0;
                caeApplyFieldToGeometry();
                caeLog(0, "отображение", "выбрано поле «%s»", tab[i].name);
            }
            ImGui::PopID();
        }
        if (!pr.results.valid)
            ImGui::TextDisabled("%s", _TR("no fields yet — run the solver", "полей пока нет — выполните расчёт"));
        ImGui::TreePop();
    }

    if (ImGui::TreeNodeEx(_TR("Inspection", "Инструменты просмотра"), gf)) {
        struct { int id; const char* en; const char* ru; } items[] = {
            { CAE_RES_LEGEND, "Legend and scale", "Легенда и шкала" },
            { CAE_RES_PROBE,  "Point probe",      "Проба в точке" },
            { CAE_RES_SLICE,  "Slices",           "Срезы" },
            { CAE_RES_PLOT,   "Plots",            "Графики" },
            { CAE_RES_TABLE,  "Key values table", "Таблица величин" },
            { CAE_RES_CONV,   "Mesh convergence", "Сходимость по сетке" },
            { CAE_RES_EXPORT, "Export",           "Экспорт" },
        };
        for (auto& it : items) {
            uiDockStateDot(1);
            if (ImGui::Selectable(_TR(it.en, it.ru), v.resultSel == it.id,
                                  ImGuiSelectableFlags_None, ImVec2(0.0f, 0.0f)))
                v.resultSel = it.id;
        }
        ImGui::TreePop();
    }

    ImGui::Separator();
    ImGui::TextDisabled("%s: %s", _TR("Analysis", "Анализ"), studyAnalysisName(pr.analysis));
    ImGui::TextDisabled("%s: %s", _TR("Status", "Статус"), studyStatusName(pr.results.status));
}

// Цвет для легенды: тот же рамп, что у карты давления (единый вид программы).
ImU32 caeRampColorU32(float t) {
    CaeViewState& v = caeView();
    const float val = (float)v.scale.lo + t * (float)(v.scale.hi - v.scale.lo);
    const glm::vec3 c = pressureColorInRange(val, (float)v.scale.lo, (float)v.scale.hi);
    return IM_COL32((int)(c.x * 255.0f), (int)(c.y * 255.0f), (int)(c.z * 255.0f), 255);
}

void caeDrawResultsProps() {
    StudyProject& pr = studyProject();
    CaeViewState& v = caeView();
    const StudyUnits u = pr.unitsSI();
    const FemMesh& m = caeMesh();

    ImGui::Checkbox(_TR("Color the model by the field", "Раскрасить модель по полю"), &v.colorGeometry);
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("%s", _TR("Vertex colors are taken from the FEM field; the Cp map is turned off "
                                    "to avoid mixing two different quantities.",
                                    "Цвета вершин берутся из поля МКЭ; карта Cp отключается, чтобы не смешивать "
                                    "две разные величины."));
    if (ImGui::Button(_TR("Apply field to geometry", "Применить поле к геометрии"))) caeApplyFieldToGeometry();
    ImGui::SameLine();
    if (ImGui::Button(_TR("Restore Cp coloring", "Вернуть раскраску по Cp"))) {
        v.colorGeometry = false;
        caeColorOverride = false;
        showPressure = true;
        updateVertexColors();
        caeLog(0, "отображение", "возвращена раскраска по коэффициенту давления");
    }
    ImGui::Separator();

    // имя и единицы текущего поля
    size_t cnt = 0;
    const ResultFieldInfo* tab = resultFieldTable(&cnt);
    const ResultFieldInfo* fi = nullptr;
    for (size_t i = 0; i < cnt; ++i) if (tab[i].id == v.field) fi = &tab[i];
    if (!fi) fi = &tab[0];
    const char* unit = resultUnitName(fi->unitKind, pr.units);
    const double usize = resultUnitSize(fi->unitKind, u);
    char b[288];
    std::snprintf(b, sizeof(b), "%s: %s (%s)", _TR("Field", "Поле"), fi->name, unit);
    ImGui::TextUnformatted(b);

    if (v.resultSel == CAE_RES_LEGEND || v.resultSel == 0) {
        ImGui::TextUnformatted(_TR("Legend and scale", "Легенда и шкала"));
        v.scale.field = v.field;
        const bool symmetric = (v.field == ResultFieldId::StressXX || v.field == ResultFieldId::StressYY ||
                                v.field == ResultFieldId::StressZZ || v.field == ResultFieldId::StressXY ||
                                v.field == ResultFieldId::StressXZ || v.field == ResultFieldId::StressYZ ||
                                v.field == ResultFieldId::Ux || v.field == ResultFieldId::Uy ||
                                v.field == ResultFieldId::Uz);
        resultScaleUpdate(v.scale, pr.results, symmetric || v.legendSymmetric);
        if (pr.results.valid) {
            std::snprintf(b, sizeof(b), "%s: %.6g %s   %s: %.6g %s",
                          _TR("min", "мин"), unitToDisplay(v.scale.dataMin, usize), unit,
                          _TR("max", "макс"), unitToDisplay(v.scale.dataMax, usize), unit);
            ImGui::TextUnformatted(b);
        }
        if (ImGui::Checkbox(_TR("Auto range", "Автоматический диапазон"), &v.scale.autoRange))
            caeApplyFieldToGeometry();
        if (!v.scale.autoRange) {
            double lo = unitToDisplay(v.scale.manualLo, usize), hi = unitToDisplay(v.scale.manualHi, usize);
            ImGui::InputDouble(_TR("Scale min", "Минимум шкалы"), &lo, 0, 0, "%.6g");
            ImGui::InputDouble(_TR("Scale max", "Максимум шкалы"), &hi, 0, 0, "%.6g");
            v.scale.manualLo = unitFromDisplay(lo, usize);
            v.scale.manualHi = unitFromDisplay(hi, usize);
            resultScaleUpdate(v.scale, pr.results, symmetric || v.legendSymmetric);
            if (ImGui::Button(_TR("Apply manual range", "Применить ручной диапазон"))) caeApplyFieldToGeometry();
            ImGui::SameLine();
            if (ImGui::Button(_TR("Take from data", "Взять из данных"))) {
                v.scale.manualLo = v.scale.dataMin; v.scale.manualHi = v.scale.dataMax;
                caeApplyFieldToGeometry();
            }
        }
        ImGui::Checkbox(_TR("Symmetric range around zero", "Симметричный диапазон относительно нуля"),
                        &v.legendSymmetric);
        std::snprintf(b, sizeof(b), "%s: %.6g .. %.6g %s", _TR("Scale", "Шкала"),
                      unitToDisplay(v.scale.lo, usize), unitToDisplay(v.scale.hi, usize), unit);
        ImGui::TextUnformatted(b);
        // легенда-полоса
        const float w = ImGui::GetContentRegionAvail().x - 8.0f;
        std::snprintf(b, sizeof(b), "%s, %s", fi->name, unit);
        char loTxt[96], hiTxt[96];
        std::snprintf(loTxt, sizeof(loTxt), "%.4g", unitToDisplay(v.scale.lo, usize));
        std::snprintf(hiTxt, sizeof(hiTxt), "%.4g", unitToDisplay(v.scale.hi, usize));
        uiDockLegendBar(w > 60.0f ? w : 60.0f, 18.0f, b, loTxt, hiTxt, caeRampColorU32);
        ImGui::TextWrapped("%s", _TR("The ramp is the same as for the pressure map (the colormap is chosen in the "
                                     "Model workspace), so results and CFD look consistent.",
                                     "Рамп тот же, что у карты давления (палитра выбирается в пространстве «Модель»), "
                                     "поэтому результаты и CFD выглядят согласованно."));
    }
    else if (v.resultSel == CAE_RES_PROBE) {
        ImGui::TextUnformatted(_TR("Point probe", "Проба в точке"));
        ImGui::Checkbox(_TR("Enabled", "Включено"), &v.probeEnabled);
        ImGui::PushItemWidth(-1);
        ImGui::InputDouble(_TR("X, m", "X, м"), &v.probeX, 0, 0, "%.6g");
        ImGui::InputDouble(_TR("Y, m", "Y, м"), &v.probeY, 0, 0, "%.6g");
        ImGui::InputDouble(_TR("Z, m", "Z, м"), &v.probeZ, 0, 0, "%.6g");
        ImGui::PopItemWidth();
        if (m.built) {
            if (ImGui::Button(_TR("Center of bounding box", "Центр габарита"))) {
                v.probeX = 0.5 * (pr.geomMinX + pr.geomMaxX);
                v.probeY = 0.5 * (pr.geomMinY + pr.geomMaxY);
                v.probeZ = 0.5 * (pr.geomMinZ + pr.geomMaxZ);
            }
            ImGui::SameLine();
            if (ImGui::Button(_TR("Sample", "Измерить"))) v.probeValid = true;
            if (v.probeEnabled || v.probeValid) {
                double val = 0.0;
                const std::vector<double>* data = resultFieldData(pr.results, v.field);
                const bool got = data && femSampleField(m, *data, v.probeX, v.probeY, v.probeZ, val);
                v.probeValid = got;
                v.probeValue = got ? val : 0.0;
                if (got) {
                    const aeroui::ThemePalette& palR = aeroui::themePalette(uiTheme);
                    std::snprintf(b, sizeof(b), "%s = %.6g %s", fi->name, unitToDisplay(val, usize), unit);
                    ImGui::TextColored(palR.accent, "%s", b);
                    std::snprintf(b, sizeof(b), "%s: (%.6g, %.6g, %.6g) м", _TR("Point", "Точка"),
                                  v.probeX, v.probeY, v.probeZ);
                    ImGui::TextUnformatted(b);
                    std::snprintf(b, sizeof(b), "%s: %.4f", _TR("Position in scale", "Положение в шкале"),
                                  resultScaleT(v.scale, val));
                    ImGui::TextUnformatted(b);
                } else {
                    ImGui::TextColored(aeroui::themePalette(uiTheme).warnCol, "%s",
                                       _TR("point is outside the body or the field is not computed",
                                           "точка вне тела или поле не рассчитано"));
                }
            }
            ImGui::TextWrapped("%s", _TR("Value is trilinear interpolation of the nodal field. If any of the 8 "
                                         "surrounding nodes is outside the body, the nearest existing node value is "
                                         "returned instead of extrapolating through the void.",
                                         "Значение — трилинейная интерполяция узловых данных. Если хотя бы один из 8 "
                                         "окрестных узлов вне тела, возвращается значение ближайшего существующего "
                                         "узла, а не экстраполяция через пустоту."));
        }
    }
    else if (v.resultSel == CAE_RES_SLICE) {
        ImGui::TextUnformatted(_TR("Slices", "Срезы"));
        const char* axes[] = { "X", "Y", "Z" };
        ImGui::Combo(_TR("Plane normal", "Нормаль плоскости"), &v.sliceAxis, axes, 3);
        if (v.sliceAxis < 0) v.sliceAxis = 0;
        if (v.sliceAxis > 2) v.sliceAxis = 2;
        double cmin = (v.sliceAxis == 0) ? pr.geomMinX : (v.sliceAxis == 1 ? pr.geomMinY : pr.geomMinZ);
        double cmax = (v.sliceAxis == 0) ? pr.geomMaxX : (v.sliceAxis == 1 ? pr.geomMaxY : pr.geomMaxZ);
        if (!(cmax > cmin)) { cmin = 0.0; cmax = 1.0; }
        ImGui::SliderScalar(_TR("Plane coordinate, m", "Координата плоскости, м"), ImGuiDataType_Double,
                            &v.sliceCoord, &cmin, &cmax, "%.6g");
        ImGui::SliderInt(_TR("Samples per side", "Отсчётов на сторону"), &v.sliceSamples, 8, 128);
        ImGui::Checkbox(_TR("Show slice", "Показать срез"), &v.sliceEnabled);
        if (ImGui::Button(_TR("Build slice", "Построить срез"))) {
            const std::vector<double>* data = resultFieldData(pr.results, v.field);
            if (!data) caeLog(2, "срезы", "нет данных поля — выполните расчёт");
            else if (!resultBuildSlice(v.slice, m, *data, v.sliceAxis, v.sliceCoord, v.sliceSamples))
                caeLog(2, "срезы", "срез не построен: точка вне тела или поле пусто");
            else {
                v.sliceEnabled = true;
                caeLog(0, "срезы", "срез %c = %.6g м: %d x %d отсчётов, значения %.6g .. %.6g %s",
                       "XYZ"[v.sliceAxis], v.sliceCoord, v.slice.nu, v.slice.nv,
                       unitToDisplay(v.slice.vmin, usize), unitToDisplay(v.slice.vmax, usize), unit);
            }
        }
        if (v.slice.ok) {
            std::snprintf(b, sizeof(b), "%c = %.6g м, %d x %d, %.6g .. %.6g %s",
                          "XYZ"[v.slice.axis], v.slice.coord, v.slice.nu, v.slice.nv,
                          unitToDisplay(v.slice.vmin, usize), unitToDisplay(v.slice.vmax, usize), unit);
            ImGui::TextUnformatted(b);
            // тепловая карта среза
            const float cell = 8.0f;
            const float w = (float)v.slice.nu * cell;
            const float h = (float)v.slice.nv * cell;
            const ImVec2 p = ImGui::GetCursorScreenPos();
            ImDrawList* dl = ImGui::GetWindowDrawList();
            for (int j = 0; j < v.slice.nv; ++j)
            for (int i = 0; i < v.slice.nu; ++i) {
                const size_t idx = (size_t)j * (size_t)v.slice.nu + (size_t)i;
                ImU32 col = ImGui::GetColorU32(aeroui::themePalette(uiTheme).bgCanvas);
                if (v.slice.valid[idx]) {
                    const float t = (float)resultScaleT(v.scale, v.slice.values[idx]);
                    const glm::vec3 c = pressureColorInRange(
                        (float)v.scale.lo + t * (float)(v.scale.hi - v.scale.lo),
                        (float)v.scale.lo, (float)v.scale.hi);
                    col = IM_COL32((int)(c.x * 255.0f), (int)(c.y * 255.0f), (int)(c.z * 255.0f), 255);
                }
                dl->AddRectFilled(ImVec2(p.x + i * cell, p.y + h - (j + 1) * cell),
                                  ImVec2(p.x + (i + 1) * cell, p.y + h - j * cell), col);
            }
            dl->AddRect(p, ImVec2(p.x + w, p.y + h), ImGui::GetColorU32(ImGuiCol_Border));
            ImGui::Dummy(ImVec2(w, h));
        }
    }
    else if (v.resultSel == CAE_RES_PLOT) {
        ImGui::TextUnformatted(_TR("Plots along a line", "Графики вдоль линии"));
        ImGui::TextWrapped("%s", _TR("Line from point A to point B; values are sampled from the nodal field.",
                                     "Линия от точки A до точки B; значения берутся из узловых данных поля."));
        // концы линии живут в состоянии просмотра (CaeViewState), а не в static
        // внутри панели — см. пояснение в results_view.h
        double& ax = v.lineAx; double& ay = v.lineAy; double& az = v.lineAz;
        double& bx = v.lineBx; double& by = v.lineBy; double& bz = v.lineBz;
        ImGui::PushItemWidth(-1);
        ImGui::InputDouble(_TR("A X, m", "A X, м"), &ax, 0, 0, "%.6g");
        ImGui::InputDouble(_TR("A Y, m", "A Y, м"), &ay, 0, 0, "%.6g");
        ImGui::InputDouble(_TR("A Z, m", "A Z, м"), &az, 0, 0, "%.6g");
        ImGui::InputDouble(_TR("B X, m", "B X, м"), &bx, 0, 0, "%.6g");
        ImGui::InputDouble(_TR("B Y, m", "B Y, м"), &by, 0, 0, "%.6g");
        ImGui::InputDouble(_TR("B Z, m", "B Z, м"), &bz, 0, 0, "%.6g");
        ImGui::PopItemWidth();
        if (ImGui::Button(_TR("Build plot", "Построить график"))) {
            const std::vector<double>* data = resultFieldData(pr.results, v.field);
            if (!data) caeLog(2, "графики", "нет данных поля — выполните расчёт");
            else if (!resultBuildLine(v.line, m, *data, ax, ay, az, bx, by, bz, 64))
                caeLog(2, "графики", "линия не пересекает тело");
            else
                caeLog(0, "графики", "график построен: %zu точек вдоль линии длиной %.6g м",
                       v.line.v.size(), v.line.s.back());
        }
        if (v.line.ok) {
            std::vector<float> xs(v.line.s.size()), ys(v.line.v.size());
            for (size_t i = 0; i < v.line.v.size(); ++i) {
                xs[i] = (float)v.line.s[i];
                ys[i] = (float)unitToDisplay(v.line.v[i], usize);
            }
            char lbl[192];
            std::snprintf(lbl, sizeof(lbl), "%s, %s", fi->name, unit);
            ImGui::PlotLines(lbl, ys.data(), (int)ys.size(), 0, nullptr,
                             FLT_MAX, FLT_MAX, ImVec2(-1, 90));
            std::snprintf(b, sizeof(b), "%s, %s", _TR("distance along the line", "координата вдоль линии"), _TR("m", "м"));
            ImGui::PlotLines(b, xs.data(), (int)xs.size(), 0, nullptr, FLT_MAX, FLT_MAX, ImVec2(-1, 40));
        }
        ImGui::Separator();
        ImGui::TextUnformatted(_TR("Solver residual history", "История невязки решателя"));
        if (pr.results.residualHistory.empty())
            ImGui::TextDisabled("%s", _TR("no history yet", "истории пока нет"));
        else {
            std::vector<float> lg;
            lg.reserve(pr.results.residualHistory.size());
            for (double rr : pr.results.residualHistory) {
                const double d = (rr > 1e-16) ? std::log10(rr) : -16.0;
                lg.push_back((float)d);
            }
            ImGui::PlotLines("log10(||r||/||f||)", lg.data(), (int)lg.size(), 0, nullptr,
                             FLT_MAX, FLT_MAX, ImVec2(-1, 70));
        }
    }
    else if (v.resultSel == CAE_RES_TABLE) {
        ImGui::TextUnformatted(_TR("Key values", "Ключевые величины"));
        std::vector<ResultKeyValue> kv = resultKeyValues(pr, m);
        if (ImGui::BeginTable("##caeKv", 3, ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg |
                                             ImGuiTableFlags_ScrollY)) {
            ImGui::TableSetupColumn(_TR("Quantity", "Величина"), ImGuiTableColumnFlags_WidthStretch, 0.42f);
            ImGui::TableSetupColumn(_TR("Value", "Значение"), ImGuiTableColumnFlags_WidthStretch, 0.30f);
            ImGui::TableSetupColumn(_TR("Note", "Примечание"), ImGuiTableColumnFlags_WidthStretch, 0.28f);
            ImGui::TableHeadersRow();
            for (const ResultKeyValue& e : kv) {
                ImGui::TableNextRow();
                ImGui::TableNextColumn(); ImGui::TextUnformatted(e.name.c_str());
                ImGui::TableNextColumn();
                if (e.unitKind == 6) ImGui::Text("%s", e.note.empty() ? "-" : e.note.c_str());
                else {
                    char vb[160];
                    std::snprintf(vb, sizeof(vb), "%.6g %s",
                                  unitToDisplay(e.valueSI, resultUnitSize(e.unitKind, u)),
                                  resultUnitName(e.unitKind, pr.units));
                    ImGui::TextUnformatted(vb);
                }
                ImGui::TableNextColumn();
                ImGui::TextDisabled("%s", (e.unitKind == 6) ? "" : e.note.c_str());
            }
            ImGui::EndTable();
        }
    }
    else if (v.resultSel == CAE_RES_CONV) {
        ImGui::TextUnformatted(_TR("Mesh convergence", "Сходимость по сетке"));
        ImGui::TextWrapped("%s", _TR("The program does not claim accuracy it has not verified: run the same case at "
                                     "three resolutions and look at the change of the key value. Automatic error "
                                     "estimation (Richardson) is not implemented.",
                                     "Программа не заявляет точность, которую не проверила: выполните один и тот же "
                                     "случай на трёх разрешениях и посмотрите на изменение ключевой величины. "
                                     "Автоматическая оценка погрешности (Ричардсон) не реализована."));
        if (ImGui::Button(_TR("Run at 3 resolutions (0.5x, 1x, 1.5x)", "Прогнать на 3 разрешениях (0.5x, 1x, 1.5x)"),
                          ImVec2(-1, 0)))
            caeRunMeshConvergence();
        if (v.convergence.empty()) ImGui::TextDisabled("%s", _TR("no data yet", "данных пока нет"));
        else if (ImGui::BeginTable("##caeConv", 7, ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg)) {
            ImGui::TableSetupColumn(_TR("res", "разр"));
            ImGui::TableSetupColumn(_TR("elements", "элементов"));
            ImGui::TableSetupColumn(_TR("nodes", "узлов"));
            ImGui::TableSetupColumn(_TR("iters", "итераций"));
            ImGui::TableSetupColumn(_TR("residual", "невязка"));
            ImGui::TableSetupColumn(_TR("time, ms", "время, мс"));
            ImGui::TableSetupColumn(pr.analysis == StudyAnalysis::LinearStatic
                                        ? _TR("max |u|", "макс |u|") : _TR("max T", "макс T"));
            ImGui::TableHeadersRow();
            for (const CaeViewState::MeshPoint& p : v.convergence) {
                ImGui::TableNextRow();
                ImGui::TableNextColumn(); ImGui::Text("%d", p.resolution);
                ImGui::TableNextColumn(); ImGui::Text("%d", p.elements);
                ImGui::TableNextColumn(); ImGui::Text("%d", p.nodes);
                ImGui::TableNextColumn(); ImGui::Text("%d", p.iterations);
                ImGui::TableNextColumn(); ImGui::Text("%.2e", p.residual);
                ImGui::TableNextColumn(); ImGui::Text("%.1f", p.timeMs);
                ImGui::TableNextColumn();
                ImGui::Text("%.6g %s", unitToDisplay(p.maxValue, pr.analysis == StudyAnalysis::LinearStatic ? u.length : u.temp),
                            pr.analysis == StudyAnalysis::LinearStatic ? unitNameLength(pr.units) : unitNameTemp(pr.units));
            }
            ImGui::EndTable();
        }
    }
    else if (v.resultSel == CAE_RES_EXPORT) {
        ImGui::TextUnformatted(_TR("Export", "Экспорт"));
        ImGui::TextWrapped("%s", _TR("CSV contains node coordinates and field values in SI (the unit system is "
                                     "recorded in the header). The report contains the setup, the mesh, the solver "
                                     "settings, the results and the warnings.",
                                     "CSV содержит координаты узлов и значения полей в СИ (система единиц записана в "
                                     "заголовке). Отчёт содержит постановку, сетку, настройки решателя, результаты и "
                                     "предупреждения."));
        if (ImGui::Button(_TR("Export results to CSV…", "Экспорт результатов в CSV…"), ImVec2(-1, 0))) caeExportCSV();
        if (ImGui::Button(_TR("Export report (TXT)…", "Экспорт отчёта (TXT)…"), ImVec2(-1, 0))) caeExportReport();
        ImGui::Separator();
        ImGui::TextUnformatted(_TR("Study project file", "Файл проекта исследования"));
        ImGui::TextWrapped("%s: %s", _TR("Path", "Путь"),
                           pr.projectPath.empty() ? _TR("(not saved)", "(не сохранён)") : pr.projectPath.c_str());
        if (ImGui::Button(_TR("Save study…", "Сохранить исследование…"), ImVec2(-1, 0))) caeSaveStudy();
        if (ImGui::Button(_TR("Load study…", "Загрузить исследование…"), ImVec2(-1, 0))) caeLoadStudy();
        ImGui::Separator();
        ImGui::TextUnformatted(_TR("Report preview", "Предпросмотр отчёта"));
        const std::string rep = studyBuildReport(pr, m);
        ImGui::BeginChild("##caeReport", ImVec2(-1, 220), true);
        ImGui::TextUnformatted(rep.c_str());
        ImGui::EndChild();
    }
}

// -----------------------------------------------------
// Нижние вкладки оболочки (кроме «Сообщения», которую рисует ui.cpp из общего
// журнала — чтобы не дублировать лог).
// -----------------------------------------------------
void caeDrawBottomConvergence() {
    StudyProject& pr = studyProject();
    CaeViewState& v = caeView();
    ImGui::TextDisabled("%s", _TR("FEM solver convergence (CG, relative residual)",
                                  "Сходимость решателя МКЭ (CG, относительная невязка)"));
    char b[256];
    std::snprintf(b, sizeof(b), "%s: %s | %s: %d | %s: %.3e | %s: %.1f %s | %s: %d",
                  _TR("status", "статус"), studyStatusName(pr.results.status),
                  _TR("iterations", "итераций"), pr.results.iterations,
                  _TR("residual", "невязка"), pr.results.finalResidual,
                  _TR("time", "время"), pr.results.solveTimeMs, _TR("ms", "мс"),
                  _TR("DOFs", "степеней свободы"), pr.results.dofs);
    ImGui::TextUnformatted(b);
    std::snprintf(b, sizeof(b), "%s: %d | %s: %.2e | %s: %.2e | %s: %.1e",
                  _TR("tolerance", "допуск"), pr.solver.maxIterations,
                  _TR("criterion", "критерий"), pr.solver.relTolerance,
                  _TR("initial residual", "начальная невязка"), pr.results.initialResidual,
                  _TR("final residual", "итоговая невязка"), pr.results.finalResidual);
    ImGui::TextUnformatted(b);
    const bool conv = pr.results.finalResidual <= pr.solver.relTolerance;
    const aeroui::ThemePalette& palC = aeroui::themePalette(uiTheme);
    ImGui::TextColored(conv ? palC.okCol : palC.warnCol, "%s",
                       conv ? _TR("convergence criterion is met", "критерий сходимости выполнен")
                            : _TR("convergence criterion NOT met — result is not trustworthy",
                                  "критерий сходимости НЕ выполнен — результату нельзя доверять"));
    if (!pr.results.residualHistory.empty()) {
        std::vector<float> lg;
        lg.reserve(pr.results.residualHistory.size());
        for (double rr : pr.results.residualHistory)
            lg.push_back((float)((rr > 1e-16) ? std::log10(rr) : -16.0));
        ImGui::PlotLines("log10 ||r||/||f||", lg.data(), (int)lg.size(), 0, nullptr,
                         FLT_MAX, FLT_MAX, ImVec2(-1, 64));
    } else {
        ImGui::TextDisabled("%s", _TR("no residual history — run the solver", "нет истории невязки — выполните расчёт"));
    }
    if (!v.convergence.empty()) {
        ImGui::Separator();
        ImGui::TextDisabled("%s", _TR("Mesh study", "Исследование по сеткам"));
        for (const CaeViewState::MeshPoint& p : v.convergence) {
            std::snprintf(b, sizeof(b), "разр %2d: элементов %6d, узлов %6d, итераций %4d, невязка %.2e, %.1f мс, ключевая величина %.6g",
                          p.resolution, p.elements, p.nodes, p.iterations, p.residual, p.timeMs, p.maxValue);
            ImGui::TextUnformatted(b);
        }
    }
    (void)v;
}

void caeDrawBottomPlots() {
    CaeViewState& v = caeView();
    StudyProject& pr = studyProject();
    const StudyUnits u = pr.unitsSI();
    size_t cnt = 0;
    const ResultFieldInfo* tab = resultFieldTable(&cnt);
    const ResultFieldInfo* fi = nullptr;
    for (size_t i = 0; i < cnt; ++i) if (tab[i].id == v.field) fi = &tab[i];
    if (!fi) fi = &tab[0];
    const double usize = resultUnitSize(fi->unitKind, u);
    char b[192];
    std::snprintf(b, sizeof(b), "%s, %s", fi->name, resultUnitName(fi->unitKind, pr.units));
    if (v.line.ok) {
        std::vector<float> ys(v.line.v.size());
        for (size_t i = 0; i < v.line.v.size(); ++i) ys[i] = (float)unitToDisplay(v.line.v[i], usize);
        ImGui::PlotLines(b, ys.data(), (int)ys.size(), 0, nullptr, FLT_MAX, FLT_MAX, ImVec2(-1, 80));
        ImGui::TextDisabled("%s", _TR("distance along the line, m", "координата вдоль линии, м"));
    } else {
        ImGui::TextDisabled("%s", _TR("no line plot — build one in the Results workspace",
                                      "нет графика — постройте его в пространстве «Результаты»"));
    }
    ImGui::Separator();
    if (v.slice.ok) {
        std::snprintf(b, sizeof(b), "%s: %c = %.6g м, %d x %d, %.6g .. %.6g %s",
                      _TR("slice", "срез"), "XYZ"[v.slice.axis], v.slice.coord, v.slice.nu, v.slice.nv,
                      unitToDisplay(v.slice.vmin, usize), unitToDisplay(v.slice.vmax, usize),
                      resultUnitName(fi->unitKind, pr.units));
        ImGui::TextUnformatted(b);
        // профиль через середину среза
        const int mid = v.slice.nv / 2;
        std::vector<float> prof((size_t)v.slice.nu, 0.0f);
        for (int i = 0; i < v.slice.nu; ++i)
            prof[(size_t)i] = (float)unitToDisplay(v.slice.values[(size_t)mid * v.slice.nu + i], usize);
        ImGui::PlotLines(_TR("profile through the slice center", "профиль через середину среза"),
                         prof.data(), (int)prof.size(), 0, nullptr, FLT_MAX, FLT_MAX, ImVec2(-1, 60));
    } else {
        ImGui::TextDisabled("%s", _TR("no slice", "среза нет"));
    }
}

void caeDrawBottomResults() {
    StudyProject& pr = studyProject();
    caeDrawResultsSummary(pr, pr.unitsSI());
}

void caeDrawBottomMessages() {
    const std::vector<CaeMessage>& msgs = caeMessages();
    ImGui::TextDisabled("%s", _TR("Study messages: separate lines for mesh, boundary conditions and convergence",
                                  "Сообщения исследования: отдельно по сетке, граничным условиям и сходимости"));
    static int filterLevel = -1;   // -1 = все, 0 инфо, 1 предупреждения, 2 ошибки
    const char* fItems[] = { _TR("all", "все"), _TR("info", "инфо"),
                             _TR("warnings", "предупреждения"), _TR("errors", "ошибки") };
    ImGui::SetNextItemWidth(180);
    ImGui::Combo(_TR("Filter", "Фильтр"), &filterLevel, fItems, 4);
    ImGui::SameLine();
    if (ImGui::Button(_TR("Clear", "Очистить"))) caeClearMessages();
    ImGui::SameLine();
    ImGui::TextDisabled("%s: %zu", _TR("Records", "Записей"), msgs.size());
    ImGui::BeginChild("##caeMsgs", ImVec2(-1, -1), false);
    const int want = filterLevel - 1;
    const aeroui::ThemePalette& palM = aeroui::themePalette(uiTheme);
    for (long long i = (long long)msgs.size() - 1; i >= 0; --i) {
        const CaeMessage& m = msgs[(size_t)i];
        if (want >= 0 && m.level != want) continue;
        ImVec4 col = palM.textPrimary;
        const char* tag = _TR("Info", "Инфо");
        if (m.level == 1) { col = palM.warnCol; tag = _TR("Warn", "Предупр."); }
        if (m.level == 2) { col = palM.errCol;  tag = _TR("Error", "Ошибка"); }
        ImGui::TextColored(col, "[%s][%s] %s", tag, m.category.c_str(), m.text.c_str());
    }
    if (msgs.empty())
        ImGui::TextDisabled("%s", _TR("no messages yet — build the mesh and run the solver",
                                      "сообщений пока нет — постройте сетку и выполните расчёт"));
    ImGui::EndChild();
}

// -----------------------------------------------------
// v1.34.0 — открыть модель по известному пути: загрузка, сообщения и список
// недавних в одном месте. Пункты меню «Недавние модели» и «Демо-тела»
// вызывают ровно это, поэтому ведут себя одинаково (и одинаково логируются).
// -----------------------------------------------------
