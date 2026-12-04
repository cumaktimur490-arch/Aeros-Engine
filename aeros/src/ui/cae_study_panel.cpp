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
// Состояние узла дерева: 0 не настроено, 1 готово, 2 предупреждение, 3 ошибка,
// 4 решено. Берётся из фактической валидации, а не «нарисовано».
// -----------------------------------------------------
int caeNodeState(const StudyProject& pr, const char* nodeName) {
    int worst = 0;
    for (const StudyIssue& i : pr.issues) {
        if (i.node != nodeName) continue;
        const int lv = (i.level == StudyNodeState::Error) ? 3 : 2;
        if (lv > worst) worst = lv;
    }
    if (worst > 0) return worst;
    // узел настроен, если по нему нет замечаний
    return 1;
}

int caeRootState(const StudyProject& pr) {
    if (pr.results.valid && pr.results.status == StudySolveStatus::Converged) return 4;
    int worst = 0;
    for (const StudyIssue& i : pr.issues) {
        const int lv = (i.level == StudyNodeState::Error) ? 3 : 2;
        if (lv > worst) worst = lv;
    }
    if (worst == 0 && pr.geometryLoaded) return 1;
    if (!pr.geometryLoaded && worst == 0) return 0;
    return worst;
}

// -----------------------------------------------------
// Ввод величины с переводом между СИ и единицами интерфейса. Подпись всегда
// содержит единицу, чтобы значения разных систем не смешивались на экране.
// -----------------------------------------------------
bool caeInputSI(const char* label, double* si, const StudyUnits& u, double unitSize,
                       const char* unitName, double step) {
    if (!si) return false;
    double disp = unitToDisplay(*si, unitSize);
    if (!std::isfinite(disp)) disp = 0.0;
    char lbl[224];
    std::snprintf(lbl, sizeof(lbl), "%s, %s", label, unitName ? unitName : "");
    const bool changed = ImGui::InputDouble(lbl, &disp, step, step > 0 ? step * 10.0 : 0.0, "%.6g");
    if (changed && std::isfinite(disp)) *si = unitFromDisplay(disp, unitSize);
    (void)u;
    return changed;
}

// Текст «значение + единица» для вывода (без редактирования).
void caeTextSI(const char* label, double si, double unitSize, const char* unitName) {
    char b[256];
    std::snprintf(b, sizeof(b), "%s: %.6g %s", label, unitToDisplay(si, unitSize), unitName ? unitName : "");
    ImGui::TextUnformatted(b);
}

// -----------------------------------------------------
// Дерево исследования (левая панель, рабочее пространство «Исследование»).
// -----------------------------------------------------
void caeDrawStudyTree() {
    StudyProject& pr = studyProject();
    CaeViewState& v = caeView();
    pr.issues = studyValidate(pr);

    const ImGuiTreeNodeFlags gf = ImGuiTreeNodeFlags_DefaultOpen | ImGuiTreeNodeFlags_SpanAvailWidth;

    if (ImGui::TreeNodeEx(_TR("Study", "Исследование"), gf)) {
        uiDockStateDot(caeRootState(pr));
        if (ImGui::Selectable(studyAnalysisName(pr.analysis), v.studySel == CAE_STUDY_ANALYSIS,
                              ImGuiSelectableFlags_None, ImVec2(0.0f, 0.0f)))
            v.studySel = CAE_STUDY_ANALYSIS;
        uiDockStateDot(caeNodeState(pr, "Геометрия"));
        if (ImGui::Selectable(_TR("Geometry", "Геометрия"), v.studySel == CAE_STUDY_GEOMETRY,
                              ImGuiSelectableFlags_None, ImVec2(0.0f, 0.0f)))
            v.studySel = CAE_STUDY_GEOMETRY;
        ImGui::TreePop();
    }

    if (ImGui::TreeNodeEx(_TR("Units", "Единицы"), gf)) {
        uiDockStateDot(1);
        if (ImGui::Selectable(_TR("Unit system", "Система единиц"), v.studySel == CAE_STUDY_UNITS,
                              ImGuiSelectableFlags_None, ImVec2(0.0f, 0.0f)))
            v.studySel = CAE_STUDY_UNITS;
        ImGui::TreePop();
    }

    if (ImGui::TreeNodeEx(_TR("Materials", "Материалы"), gf)) {
        uiDockStateDot(caeNodeState(pr, "Материалы"));
        if (ImGui::Selectable(_TR("Material list", "Список материалов"), v.studySel == CAE_STUDY_MATERIALS,
                              ImGuiSelectableFlags_None, ImVec2(0.0f, 0.0f)))
            v.studySel = CAE_STUDY_MATERIALS;
        for (size_t i = 0; i < pr.materials.size(); ++i) {
            const int sel = CAE_STUDY_MAT_BASE + (int)i;
            char label[256];
            std::snprintf(label, sizeof(label), "%s%s", pr.materials[i].name.c_str(),
                          (int)i == pr.materialIndex ? "  *" : "");
            uiDockStateDot((int)i == pr.materialIndex ? 1 : 0);
            ImGui::PushID((int)i);
            if (ImGui::Selectable(label, v.studySel == sel, ImGuiSelectableFlags_None, ImVec2(0.0f, 0.0f)))
                v.studySel = sel;
            ImGui::PopID();
        }
        ImGui::TreePop();
    }

    if (ImGui::TreeNodeEx(_TR("Loads and constraints", "Нагрузки и закрепления"), gf)) {
        uiDockStateDot(caeNodeState(pr, "Нагрузки"));
        if (ImGui::Selectable(_TR("Load list", "Список условий"), v.studySel == CAE_STUDY_LOADS,
                              ImGuiSelectableFlags_None, ImVec2(0.0f, 0.0f)))
            v.studySel = CAE_STUDY_LOADS;
        for (size_t i = 0; i < pr.loads.size(); ++i) {
            const int sel = CAE_STUDY_LOAD_BASE + (int)i;
            char label[288];
            std::snprintf(label, sizeof(label), "%s [%s]%s", pr.loads[i].name.c_str(),
                          studyBCKindName(pr.loads[i].kind), pr.loads[i].enabled ? "" : "  (выкл)");
            uiDockStateDot(pr.loads[i].enabled ? 1 : 0);
            ImGui::PushID(1000 + (int)i);
            if (ImGui::Selectable(label, v.studySel == sel, ImGuiSelectableFlags_None, ImVec2(0.0f, 0.0f)))
                v.studySel = sel;
            ImGui::PopID();
        }
        ImGui::TreePop();
    }

    if (ImGui::TreeNodeEx(_TR("Mesh and solver", "Сетка и решатель"), gf)) {
        const int meshState = caeMesh().built ? 1 : 0;
        uiDockStateDot(meshState);
        if (ImGui::Selectable(_TR("Volume mesh", "Объёмная сетка"), v.studySel == CAE_STUDY_MESH,
                              ImGuiSelectableFlags_None, ImVec2(0.0f, 0.0f)))
            v.studySel = CAE_STUDY_MESH;
        uiDockStateDot(1);
        if (ImGui::Selectable(_TR("Solver settings", "Настройки решателя"), v.studySel == CAE_STUDY_SOLVER,
                              ImGuiSelectableFlags_None, ImVec2(0.0f, 0.0f)))
            v.studySel = CAE_STUDY_SOLVER;
        ImGui::TreePop();
    }

    const int resState = !pr.results.valid ? 0
                       : (pr.results.status == StudySolveStatus::Converged ? 4
                       : (pr.results.status == StudySolveStatus::NotConverged ? 2 : 3));
    uiDockStateDot(resState);
    if (ImGui::Selectable(_TR("Results", "Результаты"), v.studySel == CAE_STUDY_RESULTS,
                          ImGuiSelectableFlags_None, ImVec2(0.0f, 0.0f)))
        v.studySel = CAE_STUDY_RESULTS;

    ImGui::Separator();
    ImGui::TextDisabled("%s", _TR("* — material assigned to the study", "* — материал, назначенный исследованию"));
}

// Подпись выбранного узла дерева исследования — для заголовка панели свойств:
// пользователь всегда видит, ЧЬИ именно свойства перед ним.
const char* caeStudySelName(int sel) {
    if (sel == CAE_STUDY_ANALYSIS)  return _TR("Analysis", "Анализ");
    if (sel == CAE_STUDY_GEOMETRY)  return _TR("Geometry", "Геометрия");
    if (sel == CAE_STUDY_UNITS)     return _TR("Unit system", "Система единиц");
    if (sel == CAE_STUDY_MATERIALS) return _TR("Materials", "Материалы");
    if (sel == CAE_STUDY_LOADS)     return _TR("Loads and constraints", "Нагрузки и закрепления");
    if (sel == CAE_STUDY_MESH)      return _TR("Volume mesh", "Объёмная сетка");
    if (sel == CAE_STUDY_SOLVER)    return _TR("Solver settings", "Настройки решателя");
    if (sel == CAE_STUDY_RESULTS)   return _TR("Results", "Результаты");
    StudyProject& pr = studyProject();
    if (sel >= CAE_STUDY_MAT_BASE && sel < CAE_STUDY_LOAD_BASE) {
        const int i = sel - CAE_STUDY_MAT_BASE;
        if (i >= 0 && i < (int)pr.materials.size()) return pr.materials[(size_t)i].name.c_str();
    }
    if (sel >= CAE_STUDY_LOAD_BASE) {
        const int i = sel - CAE_STUDY_LOAD_BASE;
        if (i >= 0 && i < (int)pr.loads.size()) return pr.loads[(size_t)i].name.c_str();
    }
    return _TR("not selected", "не выбрано");
}

const char* caeResultSelName(int sel) {
    if (sel == CAE_RES_PROBE)  return _TR("Point probe", "Проба в точке");
    if (sel == CAE_RES_SLICE)  return _TR("Slices", "Срезы");
    if (sel == CAE_RES_PLOT)   return _TR("Plots", "Графики");
    if (sel == CAE_RES_TABLE)  return _TR("Key values table", "Таблица величин");
    if (sel == CAE_RES_CONV)   return _TR("Mesh convergence", "Сходимость по сетке");
    if (sel == CAE_RES_EXPORT) return _TR("Export", "Экспорт");
    CaeViewState& v = caeView();
    size_t cnt = 0;
    const ResultFieldInfo* tab = resultFieldTable(&cnt);
    for (size_t i = 0; i < cnt; ++i) if (tab[i].id == v.field) return tab[i].name;
    return _TR("Legend and scale", "Легенда и шкала");
}

// -----------------------------------------------------
// Панель свойств исследования: показывает ровно то, что выбрано в дереве.
// -----------------------------------------------------
void caeDrawStudyProps() {
    caePollAsyncSolve();
    StudyProject& pr = studyProject();
    CaeViewState& v = caeView();
    const StudyUnits u = pr.unitsSI();
    const bool isRunning = caeAsyncSolve().running.load(std::memory_order_relaxed);

    // ---- шапка: неблокирующая команда «Рассчитать» с прогрессом и отменой ----
    if (isRunning) {
        ImGui::ProgressBar((float)pr.progress, ImVec2(ImGui::GetContentRegionAvail().x - 105.0f, 0.0f));
        ImGui::SameLine();
        if (ImGui::Button(_TR("Cancel", "Отмена"), ImVec2(-1, 0))) caeSolveCancel();
    } else {
        if (ImGui::Button(_TR("Solve", "Рассчитать"), ImVec2(-1, 0))) {
            if (ImGui::GetIO().BackendPlatformUserData != nullptr)
                caeSolveStartAsync(true);
            else
                caeSolve(true);
        }
        if (ImGui::Button(_TR("Build mesh", "Построить сетку"))) caeBuildMesh();
        ImGui::SameLine();
        if (ImGui::Button(_TR("Sync geometry", "Синхронизировать геометрию"))) caeSyncGeometry();
    }
    ImGui::Text("%s: %s", _TR("Status", "Статус"), studyStatusName(pr.status));
    ImGui::Separator();

    // ---- анализ ----
    if (v.studySel == CAE_STUDY_ANALYSIS) {
        ImGui::TextUnformatted(_TR("Analysis type", "Тип анализа"));
        int a = (pr.analysis == StudyAnalysis::SteadyThermal) ? 1
              : (pr.analysis == StudyAnalysis::Modal ? 2 : 0);
        const char* items[] = {
            studyAnalysisName(StudyAnalysis::LinearStatic),
            studyAnalysisName(StudyAnalysis::SteadyThermal),
            studyAnalysisName(StudyAnalysis::Modal)
        };
        if (ImGui::Combo(_TR("Analysis", "Анализ"), &a, items, 3)) {
            pr.analysis = (a == 1) ? StudyAnalysis::SteadyThermal
                        : (a == 2 ? StudyAnalysis::Modal : StudyAnalysis::LinearStatic);
            pr.results.clear();
            pr.status = StudySolveStatus::NotStarted;
            caeLog(0, "анализ", "тип анализа изменён на «%s»; прежние результаты сброшены",
                   studyAnalysisName(pr.analysis));
        }
        ImGui::TextWrapped("%s", _TR("Linear static: small displacements, linear-elastic isotropic material, "
                                     "constraints and loads, results — displacements, stresses, von Mises.",
                                     "Линейный статический расчёт: малые перемещения, линейно-упругий изотропный "
                                     "материал, закрепления и нагрузки; результаты — перемещения, напряжения, фон Мизес."));
        ImGui::TextWrapped("%s", _TR("Steady thermal: conduction with prescribed temperatures, heat flux, "
                                     "heat generation and convection; results — temperature field and heat flux.",
                                     "Стационарная теплопередача: теплопроводность с заданными температурами, "
                                     "потоком, тепловыделением и конвекцией; результаты — поле температур и тепловой поток."));
        ImGui::TextWrapped("%s", _TR("Modal analysis: natural frequencies (Hz) and mode shapes via subspace "
                                     "inverse iteration (K * phi = omega^2 * M * phi).",
                                     "Модальный анализ: собственные частоты (Гц) и формы колебаний методом "
                                     "обратных итераций подпространства (K * phi = omega^2 * M * phi)."));
        ImGui::TextColored(ImVec4(0.75f, 0.85f, 0.95f, 1.0f), "%s",
            _TR("Transient analysis is planned for a future release.",
                "Нестационарный анализ запланирован для будущих версий."));
        ImGui::Separator();
        ImGui::TextUnformatted(_TR("Issues of the setup", "Замечания к постановке"));
        if (pr.issues.empty()) ImGui::TextDisabled("%s", _TR("no issues", "замечаний нет"));
        for (const StudyIssue& i : pr.issues) {
            ImVec4 col = (i.level == StudyNodeState::Error) ? ImVec4(1.0f, 0.4f, 0.35f, 1.0f)
                                                            : ImVec4(1.0f, 0.8f, 0.3f, 1.0f);
            ImGui::TextColored(col, "[%s] %s: %s", studyNodeStateName(i.level), i.node.c_str(), i.text.c_str());
        }
    }
    // ---- геометрия ----
    else if (v.studySel == CAE_STUDY_GEOMETRY) {
        ImGui::TextUnformatted(_TR("Geometry", "Геометрия"));
        ImGui::TextWrapped("%s: %s", _TR("Model file", "Файл модели"),
                           pr.filePath.empty() ? _TR("(not loaded)", "(не загружен)") : pr.filePath.c_str());
        ImGui::Text("%s: %d | %s: %d", _TR("Triangles", "Треугольников"), pr.triangles,
                    _TR("Vertices", "Вершин"), modelVertexCount);
        caeTextSI(_TR("Volume", "Объём"), pr.volumeM3, 1.0, "м3");
        caeTextSI(_TR("Surface area", "Площадь поверхности"), pr.areaM2, 1.0, "м2");
        char b[256];
        std::snprintf(b, sizeof(b), "%s: [%.6g .. %.6g] x [%.6g .. %.6g] x [%.6g .. %.6g] м",
                      _TR("Bounding box", "Габарит"), pr.geomMinX, pr.geomMaxX,
                      pr.geomMinY, pr.geomMaxY, pr.geomMinZ, pr.geomMaxZ);
        ImGui::TextUnformatted(b);
        std::snprintf(b, sizeof(b), "%s: %d x %d x %d (ячеек), домен [%.6g..%.6g] x [%.6g..%.6g] x [%.6g..%.6g] м",
                      _TR("Voxel grid", "Воксельная сетка"), g_voxNx, g_voxNy, g_voxNz,
                      g_voxMinX, g_voxMaxX, g_voxMinY, g_voxMaxY, g_voxMinZ, g_voxMaxZ);
        ImGui::TextWrapped("%s", b);
        ImGui::Separator();
        ImGui::TextWrapped("%s", _TR("The volume mesh is built from the voxel representation of the model "
                                     "(the same one the LBM solver uses). An STL surface alone is NOT a volume "
                                     "FEM mesh, so the geometry is staircase-approximated with the cell size.",
                                     "Объёмная сетка строится по воксельному представлению модели (тому же, что "
                                     "использует решатель LBM). Поверхность STL сама по себе НЕ является объёмной "
                                     "сеткой МКЭ, поэтому геометрия приближена ступенькой размером с ячейку."));
        if (ImGui::Button(_TR("Re-sync geometry from model", "Перенести геометрию из модели заново")))
            caeSyncGeometry();
    }
    // ---- единицы ----
    else if (v.studySel == CAE_STUDY_UNITS) {
        ImGui::TextUnformatted(_TR("Unit system", "Система единиц"));
        int sys = (int)pr.units;
        const char* items[] = { unitSystemName(StudyUnitSystem::SI), unitSystemName(StudyUnitSystem::mmMPa) };
        if (ImGui::Combo(_TR("Display units", "Единицы отображения"), &sys, items, 2)) {
            pr.units = (sys == 1) ? StudyUnitSystem::mmMPa : StudyUnitSystem::SI;
            caeLog(0, "единицы", "система единиц интерфейса: %s (ядро и файл проекта всегда в СИ)",
                   unitSystemName(pr.units));
        }
        ImGui::Separator();
        ImGui::TextUnformatted(_TR("Coherent unit set derived from the base units", "Согласованный набор единиц, выведенный из базовых"));
        char b[256];
        std::snprintf(b, sizeof(b), "длина: %g м = 1 %s", u.length, unitNameLength(pr.units));            ImGui::TextUnformatted(b);
        std::snprintf(b, sizeof(b), "напряжение: %g Па = 1 %s", u.stress, unitNameStress(pr.units));      ImGui::TextUnformatted(b);
        std::snprintf(b, sizeof(b), "сила: %g Н = 1 %s", u.force, unitNameForce(pr.units));               ImGui::TextUnformatted(b);
        std::snprintf(b, sizeof(b), "масса: %g кг = 1 %s", u.mass, unitNameDensity(pr.units));            ImGui::TextUnformatted(b);
        std::snprintf(b, sizeof(b), "плотность: %g кг/м3 = 1 %s", u.density, unitNameDensity(pr.units));  ImGui::TextUnformatted(b);
        std::snprintf(b, sizeof(b), "мощность: %g Вт = 1 %s", u.power, unitNamePower(pr.units));          ImGui::TextUnformatted(b);
        std::snprintf(b, sizeof(b), "энергия: %g Дж = 1 %s", u.energy, unitNameEnergy(pr.units));         ImGui::TextUnformatted(b);
        std::snprintf(b, sizeof(b), "теплопроводность: %g Вт/(м·K) = 1 %s", u.conductivity, unitNameConductivity(pr.units)); ImGui::TextUnformatted(b);
        std::snprintf(b, sizeof(b), "тепловой поток: %g Вт/м2 = 1 %s", u.heatFlux, unitNameHeatFlux(pr.units)); ImGui::TextUnformatted(b);
        std::snprintf(b, sizeof(b), "тепловыделение: %g Вт/м3 = 1 %s", u.heatGen, unitNameHeatGen(pr.units));   ImGui::TextUnformatted(b);
        std::snprintf(b, sizeof(b), "коэф. теплоотдачи: %g Вт/(м2·K) = 1 %s", u.hCoeff, unitNameHCoeff(pr.units)); ImGui::TextUnformatted(b);
        std::snprintf(b, sizeof(b), "температура: %s (всегда абсолютная)", unitNameTemp(pr.units));       ImGui::TextUnformatted(b);
        ImGui::Separator();
        ImGui::TextWrapped("%s", _TR("The solver core and the project file always store SI. Units affect display "
                                     "and export labels only — values are never converted twice.",
                                     "Ядро решателя и файл проекта всегда хранят СИ. Единицы влияют только на "
                                     "отображение и подписи экспорта — значения никогда не переводятся дважды."));
    }
    // ---- материалы ----
    else if (v.studySel == CAE_STUDY_MATERIALS) {
        ImGui::TextUnformatted(_TR("Materials", "Материалы"));
        int idx = pr.materialIndex;
        std::vector<const char*> names;
        for (const StudyMaterial& m : pr.materials) names.push_back(m.name.c_str());
        if (!names.empty() && ImGui::Combo(_TR("Assigned material", "Назначенный материал"), &idx,
                                           names.data(), (int)names.size())) {
            pr.materialIndex = idx;
            caeLog(0, "материалы", "назначен материал «%s»", pr.material().name.c_str());
        }
        if (ImGui::Button(_TR("Add from library", "Добавить из библиотеки"))) {
            const std::vector<StudyMaterial> lib = studyMaterialLibrary();
            ImGui::OpenPopup(_TR("Material library", "Библиотека материалов"));
            (void)lib;
        }
        if (ImGui::BeginPopupModal(_TR("Material library", "Библиотека материалов"), nullptr,
                                   ImGuiWindowFlags_AlwaysAutoResize)) {
            const std::vector<StudyMaterial> lib = studyMaterialLibrary();
            for (size_t i = 0; i < lib.size(); ++i) {
                char b[256];
                std::snprintf(b, sizeof(b), "%s  (E=%.4g %s, k=%.4g)", lib[i].name.c_str(),
                              unitToDisplay(lib[i].youngE, u.stress), unitNameStress(pr.units),
                              unitToDisplay(lib[i].conductivity, u.conductivity));
                if (ImGui::Button(b, ImVec2(-1, 0))) {
                    bool exists = false;
                    for (const StudyMaterial& m : pr.materials) if (m.name == lib[i].name) exists = true;
                    if (exists) caeLog(1, "материалы", "материал «%s» уже есть в списке", lib[i].name.c_str());
                    else { pr.materials.push_back(lib[i]); caeLog(0, "материалы", "добавлен материал «%s»", lib[i].name.c_str()); }
                    ImGui::CloseCurrentPopup();
                }
            }
            if (ImGui::Button(_TR("Close", "Закрыть"), ImVec2(-1, 0))) ImGui::CloseCurrentPopup();
            ImGui::EndPopup();
        }
        ImGui::SameLine();
        if (ImGui::Button(_TR("Remove selected", "Удалить выбранный"))) {
            if (pr.materials.size() <= 1) caeLog(2, "материалы", "нельзя удалить единственный материал");
            else {
                caeLog(0, "материалы", "удалён материал «%s»", pr.materials[(size_t)pr.materialIndex].name.c_str());
                pr.materials.erase(pr.materials.begin() + pr.materialIndex);
                pr.materialIndex = 0;
            }
        }
    }
    else if (v.studySel >= CAE_STUDY_MAT_BASE && v.studySel < CAE_STUDY_LOAD_BASE) {
        const int mi = v.studySel - CAE_STUDY_MAT_BASE;
        if (mi >= 0 && mi < (int)pr.materials.size()) {
            StudyMaterial& m = pr.materials[(size_t)mi];
            ImGui::TextUnformatted(_TR("Material properties", "Свойства материала"));
            char nm[192];
            std::strncpy(nm, m.name.c_str(), sizeof(nm) - 1); nm[sizeof(nm) - 1] = 0;
            if (ImGui::InputText(_TR("Name", "Название"), nm, sizeof(nm))) m.name = nm;
            if (ImGui::RadioButton(_TR("Assign to study", "Назначить исследованию"), pr.materialIndex == mi))
                pr.materialIndex = mi;
            ImGui::Separator();
            bool usedStructural = (pr.analysis == StudyAnalysis::LinearStatic || pr.analysis == StudyAnalysis::Modal);
            if (usedStructural) {
                if (caeInputSI(_TR("Young modulus E", "Модуль Юнга E"), &m.youngE, u, u.stress, unitNameStress(pr.units)))
                    caeLog(0, "материалы", "«%s»: E = %.6g Па", m.name.c_str(), m.youngE);
                ImGui::SetNextItemWidth(140);
                ImGui::InputDouble(_TR("Poisson ratio nu", "Коэффициент Пуассона nu"), &m.poisson, 0.01, 0.1, "%.4f");
                if (caeInputSI(_TR("Yield strength", "Предел текучести"), &m.yieldStrength, u, u.stress, unitNameStress(pr.units)))
                    caeLog(0, "материалы", "«%s»: предел текучести = %.6g Па", m.name.c_str(), m.yieldStrength);
            } else {
                ImGui::BeginDisabled(true);
                caeInputSI(_TR("Young modulus E", "Модуль Юнга E"), &m.youngE, u, u.stress, unitNameStress(pr.units));
                ImGui::EndDisabled();
                ImGui::TextDisabled("%s", _TR("not used by the thermal analysis", "не используется в тепловом анализе"));
            }
            if (caeInputSI(_TR("Density", "Плотность"), &m.density, u, u.density, unitNameDensity(pr.units)))
                caeLog(0, "материалы", "«%s»: плотность = %.6g кг/м3", m.name.c_str(), m.density);
            if (pr.analysis == StudyAnalysis::SteadyThermal) {
                if (caeInputSI(_TR("Conductivity k", "Теплопроводность k"), &m.conductivity, u, u.conductivity,
                               unitNameConductivity(pr.units)))
                    caeLog(0, "материалы", "«%s»: k = %.6g Вт/(м·K)", m.name.c_str(), m.conductivity);
            } else {
                ImGui::BeginDisabled(true);
                caeInputSI(_TR("Conductivity k", "Теплопроводность k"), &m.conductivity, u, u.conductivity,
                           unitNameConductivity(pr.units));
                ImGui::EndDisabled();
                ImGui::TextDisabled("%s", _TR("not used by the structural analysis", "не используется в прочностном анализе"));
            }
            ImGui::Separator();
            char why[288];
            if (!m.valid(why, sizeof(why)))
                ImGui::TextColored(ImVec4(1.0f, 0.4f, 0.35f, 1.0f), "%s", why);
            else
                ImGui::TextColored(ImVec4(0.4f, 0.9f, 0.4f, 1.0f), "%s", _TR("properties are valid", "свойства корректны"));
            ImGui::TextWrapped("%s", _TR("Values are stored in SI; shown in the selected display unit system.",
                                         "Значения хранятся в СИ; показаны в выбранной системе единиц."));
        }
    }
    // ---- список условий ----
    else if (v.studySel == CAE_STUDY_LOADS) {
        ImGui::TextUnformatted(_TR("Loads and constraints", "Нагрузки и закрепления"));
        if (ImGui::Button(_TR("Add condition", "Добавить условие"))) {
            StudyLoad l;
            char nm[64];
            std::snprintf(nm, sizeof(nm), "%s %zu", _TR("Condition", "Условие"), pr.loads.size() + 1);
            l.name = nm;
            l.kind = (pr.analysis == StudyAnalysis::SteadyThermal) ? StudyBCKind::Temperature : StudyBCKind::Fixed;
            if (pr.geometryLoaded) l.region = studyFaceRegion(pr, 0, false, _TR("face X-", "грань X-"));
            pr.loads.push_back(l);
            v.studySel = CAE_STUDY_LOAD_BASE + (int)pr.loads.size() - 1;
            caeLog(0, "граничные условия", "добавлено условие «%s» [%s]", l.name.c_str(), studyBCKindName(l.kind));
        }
        if (pr.analysis == StudyAnalysis::LinearStatic) {
            ImGui::SameLine();
            if (ImGui::Button(_TR("Apply CFD pressure -> FEM", "Приложить давление CFD -> МКЭ"))) {
                caeApplyCfdPressureToFem();
            }
            if (pr.cfdLoadsApplied) {
                ImGui::SameLine();
                if (ImGui::Button(_TR("Clear CFD", "Сбросить CFD"))) {
                    pr.cfdLoadsApplied = false;
                    pr.cfdNodalForces.clear();
                    pr.cfdLoadTotalN = 0.0;
                    caeLog(0, "FSI", "нагрузка давления CFD снята");
                }
                ImGui::TextColored(ImVec4(0.4f, 0.9f, 0.5f, 1.0f),
                                   "%s: %.4g Н", _TR("CFD FSI pressure active, resultant", "Давление CFD активно, сила"),
                                   pr.cfdLoadTotalN);
            }
        }
        ImGui::TextWrapped("%s", _TR("Quick presets by the faces of the model bounding box:",
                                     "Быстрые заготовки по граням габарита модели:"));
        for (int axis = 0; axis < 3; ++axis)
            for (int sign = 0; sign < 2; ++sign) {
                if (axis > 0 || sign > 0) ImGui::SameLine();
                char b[64];
                std::snprintf(b, sizeof(b), "%c%c", "XYZ"[axis], sign ? '+' : '-');
                if (!pr.geometryLoaded) { ImGui::BeginDisabled(true); ImGui::Button(b); ImGui::EndDisabled(); continue; }
                if (ImGui::Button(b)) {
                    StudyLoad l;
                    char nm[64];
                    std::snprintf(nm, sizeof(nm), "%s %zu", _TR("Condition", "Условие"), pr.loads.size() + 1);
                    l.name = nm;
                    l.kind = (pr.analysis == StudyAnalysis::SteadyThermal) ? StudyBCKind::Temperature : StudyBCKind::Fixed;
                    l.region = studyFaceRegion(pr, axis, sign != 0, b);
                    pr.loads.push_back(l);
                    v.studySel = CAE_STUDY_LOAD_BASE + (int)pr.loads.size() - 1;
                    caeLog(0, "граничные условия", "добавлено условие «%s» на грани %s [%s]",
                           l.name.c_str(), b, studyBCKindName(l.kind));
                }
            }
        ImGui::Separator();
        for (size_t i = 0; i < pr.loads.size(); ++i) {
            char b[288];
            std::snprintf(b, sizeof(b), "%zu. %s [%s]%s", i + 1, pr.loads[i].name.c_str(),
                          studyBCKindName(pr.loads[i].kind), pr.loads[i].enabled ? "" : " (выкл)");
            if (ImGui::Selectable(b, v.studySel == CAE_STUDY_LOAD_BASE + (int)i,
                                  ImGuiSelectableFlags_None, ImVec2(0.0f, 0.0f)))
                v.studySel = CAE_STUDY_LOAD_BASE + (int)i;
        }
        if (pr.loads.empty())
            ImGui::TextDisabled("%s", _TR("no conditions — the solver cannot start",
                                          "условий нет — решатель не сможет стартовать"));
    }
    else if (v.studySel >= CAE_STUDY_LOAD_BASE) {
        const int li = v.studySel - CAE_STUDY_LOAD_BASE;
        if (li >= 0 && li < (int)pr.loads.size()) {
            StudyLoad& l = pr.loads[(size_t)li];
            ImGui::TextUnformatted(_TR("Condition properties", "Свойства условия"));
            char nm[192];
            std::strncpy(nm, l.name.c_str(), sizeof(nm) - 1); nm[sizeof(nm) - 1] = 0;
            if (ImGui::InputText(_TR("Name", "Название"), nm, sizeof(nm))) l.name = nm;
            ImGui::Checkbox(_TR("Enabled", "Включено"), &l.enabled);

            // тип условия: только допустимые для текущего анализа
            std::vector<StudyBCKind> kinds;
            std::vector<const char*> knames;
            if (pr.analysis == StudyAnalysis::LinearStatic || pr.analysis == StudyAnalysis::Modal) {
                kinds = { StudyBCKind::Fixed, StudyBCKind::Displacement, StudyBCKind::Force,
                          StudyBCKind::Pressure, StudyBCKind::Gravity };
            } else {
                kinds = { StudyBCKind::Temperature, StudyBCKind::HeatFlux, StudyBCKind::HeatGeneration,
                          StudyBCKind::Convection };
            }
            for (StudyBCKind k : kinds) knames.push_back(studyBCKindName(k));
            int cur = 0;
            for (size_t i = 0; i < kinds.size(); ++i) if (kinds[i] == l.kind) cur = (int)i;
            if (ImGui::Combo(_TR("Type", "Тип"), &cur, knames.data(), (int)knames.size())) {
                l.kind = kinds[(size_t)cur];
                caeLog(0, "граничные условия", "«%s»: тип изменён на [%s]", l.name.c_str(), studyBCKindName(l.kind));
            }

            ImGui::Separator();
            ImGui::TextUnformatted(_TR("Region (metres, model coordinates)", "Область (метры, координаты модели)"));
            ImGui::PushItemWidth(ImGui::GetContentRegionAvail().x * 0.42f);
            ImGui::InputDouble(_TR("X min", "X мин"), &l.region.minX, 0, 0, "%.6g"); ImGui::SameLine();
            ImGui::InputDouble(_TR("X max", "X макс"), &l.region.maxX, 0, 0, "%.6g");
            ImGui::InputDouble(_TR("Y min", "Y мин"), &l.region.minY, 0, 0, "%.6g"); ImGui::SameLine();
            ImGui::InputDouble(_TR("Y max", "Y макс"), &l.region.maxY, 0, 0, "%.6g");
            ImGui::InputDouble(_TR("Z min", "Z мин"), &l.region.minZ, 0, 0, "%.6g"); ImGui::SameLine();
            ImGui::InputDouble(_TR("Z max", "Z макс"), &l.region.maxZ, 0, 0, "%.6g");
            ImGui::PopItemWidth();
            ImGui::Checkbox(_TR("Only nodes on the body surface", "Только узлы на поверхности тела"),
                            &l.region.onlyBoundary);
            if (pr.geometryLoaded) {
                ImGui::TextDisabled("%s", _TR("Set region to a face of the bounding box:", "Задать область гранью габарита:"));
                for (int axis = 0; axis < 3; ++axis)
                    for (int sign = 0; sign < 2; ++sign) {
                        if (axis > 0 || sign > 0) ImGui::SameLine();
                        char b[64];
                        std::snprintf(b, sizeof(b), "%c%c", "XYZ"[axis], sign ? '+' : '-');
                        if (ImGui::Button(b)) {
                            l.region = studyFaceRegion(pr, axis, sign != 0, b);
                            caeLog(0, "граничные условия", "«%s»: область = грань %s", l.name.c_str(), b);
                        }
                    }
            }
            // фильтр по нормали — для условий, заданных на поверхности
            if (studyBCIsSurface(l.kind)) {
                ImGui::Separator();
                ImGui::TextUnformatted(_TR("Face selection (outward normal)", "Выбор грани (внешняя нормаль)"));
                int ax = l.region.normalAxis + 1;
                const char* axNames[] = { _TR("any face", "любая грань"), "X", "Y", "Z" };
                if (ImGui::Combo(_TR("Normal axis", "Ось нормали"), &ax, axNames, 4))
                    l.region.normalAxis = ax - 1;
                if (l.region.normalAxis >= 0)
                    ImGui::Checkbox(_TR("Positive direction", "Положительное направление"), &l.region.normalPositive);
                ImGui::TextDisabled("%s: %s", _TR("Selected", "Выбрано"), l.region.normalName());
                ImGui::TextWrapped("%s", _TR("Without the normal filter a box region would also catch the side faces "
                                             "near the loaded end. Pick a face, not a volume.",
                                             "Без фильтра по нормали область-бокс захватывает и боковые грани у "
                                             "нагруженного торца. Выбирайте грань, а не объём."));
            }

            ImGui::Separator();
            switch (l.kind) {
                case StudyBCKind::Fixed:
                    ImGui::TextWrapped("%s", _TR("All displacement components are zero in the region "
                                                 "(u = v = w = 0).",
                                                 "В области обнуляются все компоненты перемещений (u = v = w = 0)."));
                    ImGui::TextWrapped("%s", _TR("Warning: constraining all three components on a flat end also "
                                                 "suppresses Poisson contraction, so the model is stiffer than a real "
                                                 "clamp. Refine the mesh or use a shorter constrained zone.",
                                                 "Внимание: закрепление всех трёх компонент на плоском торце подавляет "
                                                 "пуассоновское сужение, поэтому модель жёстче реального защемления. "
                                                 "Измельчайте сетку или уменьшайте зону закрепления."));
                    break;
                case StudyBCKind::Displacement:
                    caeInputSI(_TR("u_x", "u_x"), &l.vx, u, u.length, unitNameLength(pr.units));
                    caeInputSI(_TR("u_y", "u_y"), &l.vy, u, u.length, unitNameLength(pr.units));
                    caeInputSI(_TR("u_z", "u_z"), &l.vz, u, u.length, unitNameLength(pr.units));
                    break;
                case StudyBCKind::Force:
                    caeInputSI(_TR("F_x", "F_x"), &l.vx, u, u.force, unitNameForce(pr.units));
                    caeInputSI(_TR("F_y", "F_y"), &l.vy, u, u.force, unitNameForce(pr.units));
                    caeInputSI(_TR("F_z", "F_z"), &l.vz, u, u.force, unitNameForce(pr.units));
                    ImGui::TextWrapped("%s", _TR("The total force is split equally between the nodes of the region. "
                                                 "For a uniform traction use Pressure instead.",
                                                 "Суммарная сила делится поровну между узлами области. Для равномерно "
                                                 "распределённой нагрузки используйте «Давление»."));
                    break;
                case StudyBCKind::Pressure:
                    caeInputSI(_TR("Pressure p", "Давление p"), &l.value, u, u.stress, unitNameStress(pr.units));
                    ImGui::TextWrapped("%s", _TR("Consistent nodal forces p·n·A/4 on the selected faces — "
                                                 "uniform traction, not corner-concentrated loads.",
                                                 "Согласованные узловые силы p·n·A/4 на выбранных гранях — равномерная "
                                                 "нагрузка, а не сосредоточенные силы в углах."));
                    break;
                case StudyBCKind::Gravity:
                    ImGui::InputDouble(_TR("g_x, m/s2", "g_x, м/с2"), &l.vx, 0, 0, "%.6g");
                    ImGui::InputDouble(_TR("g_y, m/s2", "g_y, м/с2"), &l.vy, 0, 0, "%.6g");
                    ImGui::InputDouble(_TR("g_z, m/s2", "g_z, м/с2"), &l.vz, 0, 0, "%.6g");
                    if (ImGui::Button(_TR("Set -9.81 along Y", "Задать -9.81 по Y"))) { l.vx = 0; l.vy = -9.81; l.vz = 0; }
                    ImGui::SameLine();
                    if (ImGui::Button(_TR("Set -9.81 along Z", "Задать -9.81 по Z"))) { l.vx = 0; l.vy = 0; l.vz = -9.81; }
                    break;
                case StudyBCKind::Temperature:
                    caeInputSI(_TR("Temperature T", "Температура T"), &l.value, u, u.temp, unitNameTemp(pr.units));
                    break;
                case StudyBCKind::HeatFlux:
                    caeInputSI(_TR("Heat flux q (into the body)", "Тепловой поток q (в тело)"),
                               &l.value, u, u.heatFlux, unitNameHeatFlux(pr.units));
                    break;
                case StudyBCKind::HeatGeneration:
                    caeInputSI(_TR("Volumetric heat generation Q", "Объёмное тепловыделение Q"),
                               &l.value, u, u.heatGen, unitNameHeatGen(pr.units));
                    break;
                case StudyBCKind::Convection:
                    caeInputSI(_TR("Film coefficient h", "Коэффициент теплоотдачи h"),
                               &l.value, u, u.hCoeff, unitNameHCoeff(pr.units));
                    caeInputSI(_TR("Ambient temperature", "Температура среды"),
                               &l.ambient, u, u.temp, unitNameTemp(pr.units));
                    ImGui::TextWrapped("%s", _TR("Lumped Robin condition: f += h·T_amb·A/4, K += h·A/4 on the faces.",
                                                 "Сосредоточенное условие Робена: f += h·T_окр·A/4, K += h·A/4 на гранях."));
                    break;
            }

            ImGui::Separator();
            if (ImGui::Button(_TR("Duplicate", "Дублировать"))) {
                StudyLoad copy = l;
                char nm[96];
                std::snprintf(nm, sizeof(nm), "%s (копия)", l.name.c_str());
                copy.name = nm;
                pr.loads.push_back(copy);
                v.studySel = CAE_STUDY_LOAD_BASE + (int)pr.loads.size() - 1;
                caeLog(0, "граничные условия", "создана копия условия «%s»", l.name.c_str());
            }
            ImGui::SameLine();
            if (ImGui::Button(_TR("Delete", "Удалить"))) {
                caeLog(0, "граничные условия", "удалено условие «%s»", l.name.c_str());
                pr.loads.erase(pr.loads.begin() + li);
                v.studySel = CAE_STUDY_LOADS;
            }
        }
    }
    // ---- сетка ----
    else if (v.studySel == CAE_STUDY_MESH) {
        ImGui::TextUnformatted(_TR("Volume mesh", "Объёмная сетка"));
        if (ImGui::SliderInt(_TR("Resolution (cells along the largest side)", "Разрешение (ячеек вдоль наибольшей стороны)"),
                             &pr.mesh.resolution, 4, pr.mesh.resolutionCap))
            caeLog(0, "сетка", "разрешение сетки = %d", pr.mesh.resolution);
        ImGui::SameLine();
        if (ImGui::Button(_TR("Build", "Построить"))) caeBuildMesh();
        const FemMesh& m = caeMesh();
        if (m.built) {
            char b[288];
            std::snprintf(b, sizeof(b), "%d x %d x %d = %d гексаэдров Q1, %d узлов, %d внешних граней",
                          m.ex, m.ey, m.ez, m.elemCount, m.nodeCount, (int)m.faces.size());
            ImGui::TextUnformatted(b);
            std::snprintf(b, sizeof(b), "ячейка %.6g x %.6g x %.6g %s, объём тела %.6g м3, поверхность %.6g м2, масса %.6g кг",
                          unitToDisplay(m.hx, u.length), unitToDisplay(m.hy, u.length), unitToDisplay(m.hz, u.length),
                          unitNameLength(pr.units), m.volume, m.surfaceArea, m.massKg);
            ImGui::TextWrapped("%s", b);
            std::snprintf(b, sizeof(b), "несвязных частей: %d, худшее соотношение сторон ячейки: %.2f",
                          m.components, m.aspectWorst);
            ImGui::TextWrapped("%s", b);
            std::snprintf(b, sizeof(b), "допуск попадания узла/грани в область условия: %.4g м (половина наибольшей стороны ячейки)",
                          femMeshTolerance(m));
            ImGui::TextWrapped("%s", b);
            if (m.components > 1)
                ImGui::TextColored(ImVec4(1.0f, 0.4f, 0.35f, 1.0f),
                                   "%s", _TR("the body has several disconnected parts — without constraints on each "
                                             "of them the system is singular",
                                             "тело состоит из нескольких несвязных частей — без закреплений на каждой "
                                             "из них система сингулярна"));
        } else {
            ImGui::TextDisabled("%s", _TR("mesh is not built yet", "сетка ещё не построена"));
        }
        ImGui::Separator();
        ImGui::TextWrapped("%s", _TR("Method: hexahedral Q1 elements over the filled voxels of the model "
                                     "(structured voxel FEM). The geometry is staircase-approximated with the cell "
                                     "size, so the volume and the stress concentrators are approximate. Q1 elements "
                                     "are stiff in bending (shear locking) — refine the mesh for bending-dominated "
                                     "cases. Conjugate gradients with Jacobi preconditioning; the matrix is not "
                                     "stored (matrix-free).",
                                     "Метод: гексаэдры Q1 по заполненным вокселям модели (структурный воксельный МКЭ). "
                                     "Геометрия приближена ступенькой размером с ячейку, поэтому объём и концентраторы "
                                     "напряжений приближённые. Элементы Q1 завышают жёсткость при изгибе (shear "
                                     "locking) — измельчайте сетку в изгибных задачах. Метод сопряжённых градиентов с "
                                     "диагональным предусловливанием; матрица не хранится (matrix-free)."));
    }
    // ---- решатель ----
    else if (v.studySel == CAE_STUDY_SOLVER) {
        ImGui::TextUnformatted(_TR("Solver settings", "Настройки решателя"));
        if (ImGui::InputInt(_TR("Iteration limit", "Предел итераций"), &pr.solver.maxIterations)) {
            if (pr.solver.maxIterations < 10) pr.solver.maxIterations = 10;
            if (pr.solver.maxIterations > 200000) pr.solver.maxIterations = 200000;
        }
        ImGui::InputDouble(_TR("Relative residual tolerance ||r||/||f||", "Допуск относительной невязки ||r||/||f||"),
                           &pr.solver.relTolerance, 0, 0, "%.2e");
        if (!(pr.solver.relTolerance > 0) || pr.solver.relTolerance > 1e-2) {
            ImGui::TextColored(ImVec4(1.0f, 0.4f, 0.35f, 1.0f), "%s",
                               _TR("tolerance must be in (0 .. 1e-2]", "допуск должен быть в (0 .. 1e-2]"));
        }
        ImGui::Checkbox(_TR("Jacobi preconditioning", "Диагональное предусловливание (Jacobi)"), &pr.solver.jacobiPrecond);
        if (pr.analysis == StudyAnalysis::Modal) {
            ImGui::SliderInt(_TR("Number of natural modes", "Число собственных форм"), &pr.solver.modalModes, 1, 10);
        }
        ImGui::Separator();
        ImGui::TextWrapped("%s", _TR("The solver runs asynchronously in a background thread with live progress "
                                     "and a Cancel button. Iteration count grows with mesh size — the method "
                                     "is matrix-free Jacobi CG.",
                                     "Решатель работает асинхронно в фоновом потоке с индикатором прогресса и "
                                     "кнопкой отмены. Число итераций растёт с размером сетки (matrix-free CG)."));
    }
    // ---- результаты (в дереве исследования — сводка) ----
    else if (v.studySel == CAE_STUDY_RESULTS) {
        caeDrawResultsSummary(pr, u);
    }
    (void)v;
}

