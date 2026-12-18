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
#include "html_report.h"
#include "version.h"

FemMesh& caeMesh() { static FemMesh m; return m; }

std::vector<CaeMessage>& caeMessages() { static std::vector<CaeMessage> v; return v; }

void caeLog(int level, const char* category, const char* fmt, ...) {
    char buf[1024];
    va_list ap; va_start(ap, fmt);
    std::vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    CaeMessage m;
    m.level = level;
    m.category = category ? category : "";
    m.text = buf;
    std::vector<CaeMessage>& v = caeMessages();
    v.push_back(m);
    if (v.size() > 800) v.erase(v.begin(), v.begin() + (long)(v.size() - 800));
    // дублируем в общий журнал: отчёт F10 должен содержать и историю расчёта
    if (level >= 2)      debugLogWrite(2, "[CAE:%s] %s", m.category.c_str(), buf);
    else if (level == 1) debugLogWrite(1, "[CAE:%s] %s", m.category.c_str(), buf);
    else                 debugLogAction("cae", "%s", buf);
}

void caeClearMessages() { caeMessages().clear(); }

// -----------------------------------------------------
// Геометрия модели -> исследование. Используется ТО ЖЕ воксельное представление,
// которое движок строит для LBM: отдельного SDF-мешера не выдумываем.
// -----------------------------------------------------
bool caeSyncGeometry() {
    StudyProject& pr = studyProject();
    if (g_voxelData.empty() || g_voxNx < 2 || g_voxNy < 2 || g_voxNz < 2) {
        pr.geometryLoaded = false;
        caeLog(2, "геометрия", "воксельное представление модели не построено — загрузите STL и дождитесь построения сетки модели");
        return false;
    }
    long long solid = 0;
    for (size_t i = 0; i < g_voxelData.size(); ++i) if (g_voxelData[i]) solid++;
    if (solid <= 0) {
        pr.geometryLoaded = false;
        caeLog(2, "геометрия", "в воксельной сетке нет ни одной заполненной ячейки");
        return false;
    }
    const double dx = (double)(g_voxMaxX - g_voxMinX) / (double)g_voxNx;
    const double dy = (double)(g_voxMaxY - g_voxMinY) / (double)g_voxNy;
    const double dz = (double)(g_voxMaxZ - g_voxMinZ) / (double)g_voxNz;
    pr.geomMinX = g_voxMinX; pr.geomMinY = g_voxMinY; pr.geomMinZ = g_voxMinZ;
    pr.geomMaxX = g_voxMaxX; pr.geomMaxY = g_voxMaxY; pr.geomMaxZ = g_voxMaxZ;
    pr.triangles = modelVertexCount / 3;
    pr.volumeM3  = (double)solid * dx * dy * dz;
    pr.areaM2    = 0.0;   // площадь оценим по построенной сетке МКЭ (там она точная по граням)
    pr.geometryLoaded = true;
    if (!aeroModelPath.empty()) pr.filePath = aeroModelPath;
    caeLog(0, "геометрия", "геометрия перенесена в исследование: %lld заполненных ячеек из %zu, объём %.6g м3, габарит %.4g x %.4g x %.4g м",
           solid, g_voxelData.size(), pr.volumeM3,
           pr.geomMaxX - pr.geomMinX, pr.geomMaxY - pr.geomMinY, pr.geomMaxZ - pr.geomMinZ);
    return true;
}

// -----------------------------------------------------
// Объёмная сетка МКЭ. STL — поверхность, а не объёмная сетка, поэтому элементы
// строятся по заполненным вокселям: это законный воксельный МКЭ (Q1-гексаэдры),
// а не «расчёт по поверхности».
// -----------------------------------------------------
bool caeBuildMesh() {
    StudyProject& pr = studyProject();
    if (!pr.geometryLoaded && !caeSyncGeometry()) return false;
    const int res = pr.mesh.resolution;
    if (res < 4 || res > pr.mesh.resolutionCap) {
        caeLog(2, "сетка", "разрешение %d вне допустимого диапазона 4..%d", res, pr.mesh.resolutionCap);
        return false;
    }
    FemMesh& m = caeMesh();
    bool ok = false;
    try {
        ok = femMeshBuildFromVoxels(m, g_voxelData, g_voxNx, g_voxNy, g_voxNz,
                                    g_voxMinX, g_voxMinY, g_voxMinZ,
                                    g_voxMaxX, g_voxMaxY, g_voxMaxZ,
                                    res, pr.materialIndex, pr.material().density);
    } catch (const std::bad_alloc&) {
        // так же, как lbm.cpp / voxel_grid.cpp / particles.cpp: честный отказ,
        // а не падение процесса из-за нехватки памяти
        m = FemMesh();
        caeLog(2, "сетка", "не хватило памяти на сетку такого размера — уменьшите разрешение");
        return false;
    } catch (const std::exception& e) {
        m = FemMesh();
        caeLog(2, "сетка", "построение сетки прервано: %s", e.what());
        return false;
    }
    for (const std::string& w : m.warnings) caeLog(1, "сетка", "%s", w.c_str());
    if (!ok || !m.built) {
        caeLog(2, "сетка", "не удалось построить объёмную сетку (элементов %d)", m.elemCount);
        return false;
    }
    pr.areaM2 = m.surfaceArea;
    pr.volumeM3 = m.volume;
    caeLog(0, "сетка", "построена сетка: %d x %d x %d = %d гексаэдров Q1, %d узлов, %zu внешних граней, объём %.6g м3, масса %.6g кг",
           m.ex, m.ey, m.ez, m.elemCount, m.nodeCount, m.faces.size(), m.volume, m.massKg);
    return true;
}

// -----------------------------------------------------
// Перенос аэродинамического давления из CFD (LBM или аналитика) на внешние
// грани сетки МКЭ (FSI: согласованные узловые силы F = -p * n * A / 4).
// -----------------------------------------------------
bool caeApplyCfdPressureToFem() {
    StudyProject& pr = studyProject();
    if (!pr.geometryLoaded && !caeSyncGeometry()) return false;
    if (!caeMesh().built && !caeBuildMesh()) return false;
    const FemMesh& m = caeMesh();
    if (m.nodeCount <= 0 || m.faces.empty()) {
        caeLog(2, "FSI", "сетка пуста — перенести давление CFD невозможно");
        return false;
    }

    const bool hasLbm = lbmInitialized && lbmNx > 1 && lbmNy > 1 && lbmNz > 1 &&
                        lbmPressure.size() == (size_t)lbmNx * (size_t)lbmNy * (size_t)lbmNz;
    const float rhoAir = (std::isfinite(airDensity) && airDensity > 0.01f) ? airDensity : 1.225f;
    const float vInf = (std::isfinite(flowSpeed) && flowSpeed > 0.01f) ? flowSpeed : 10.0f;
    const float qDyn = 0.5f * rhoAir * vInf * vInf;
    const float azRad = glm::radians(flowAzimuth);
    const float elRad = glm::radians(flowElevation);
    glm::vec3 fdir(std::cos(elRad) * std::cos(azRad), std::sin(elRad), std::cos(elRad) * std::sin(azRad));
    const float flen = glm::length(fdir);
    fdir = (flen > 1e-6f) ? (fdir / flen) : glm::vec3(1.0f, 0.0f, 0.0f);

    pr.cfdNodalForces.assign((size_t)m.nodeCount * 3, 0.0);
    double sumFx = 0.0, sumFy = 0.0, sumFz = 0.0;
    int sampledLbmFaces = 0;

    for (const FemMesh::Face& fc : m.faces) {
        double p = 0.0;
        if (hasLbm) {
            const float px = (float)(fc.cx + 0.55 * fc.nx * m.hx);
            const float py = (float)(fc.cy + 0.55 * fc.ny * m.hy);
            const float pz = (float)(fc.cz + 0.55 * fc.nz * m.hz);
            const int ix = std::max(0, std::min(lbmNx - 1, (int)std::floor((px - lbmMinX) / std::max(1e-6f, lbmCellSizeX))));
            const int iy = std::max(0, std::min(lbmNy - 1, (int)std::floor((py - lbmMinY) / std::max(1e-6f, lbmCellSizeY))));
            const int iz = std::max(0, std::min(lbmNz - 1, (int)std::floor((pz - lbmMinZ) / std::max(1e-6f, lbmCellSizeZ))));
            double pSum = 0.0;
            int pCnt = 0;
            for (int dz = -1; dz <= 1; ++dz) {
                const int kz = iz + dz;
                if (kz < 0 || kz >= lbmNz) continue;
                for (int dy = -1; dy <= 1; ++dy) {
                    const int ky = iy + dy;
                    if (ky < 0 || ky >= lbmNy) continue;
                    for (int dx = -1; dx <= 1; ++dx) {
                        const int kx = ix + dx;
                        if (kx < 0 || kx >= lbmNx) continue;
                        const size_t c = ((size_t)kz * (size_t)lbmNy + (size_t)ky) * (size_t)lbmNx + (size_t)kx;
                        if (c < lbmIsSolid.size() && !lbmIsSolid[c]) {
                            const float pv = lbmPressure[c];
                            if (std::isfinite(pv)) { pSum += (double)pv; pCnt++; }
                        }
                    }
                }
            }
            if (pCnt > 0) {
                p = pSum / (double)pCnt;
                sampledLbmFaces++;
            } else {
                const size_t c = ((size_t)iz * (size_t)lbmNy + (size_t)iy) * (size_t)lbmNx + (size_t)ix;
                const float pv = lbmPressure[c];
                p = std::isfinite(pv) ? (double)pv : 0.0;
            }
        } else {
            // Аналитическая оценка аэродинамического давления Cp*q по нормали грани
            const float vn = fdir.x * (float)fc.nx + fdir.y * (float)fc.ny + fdir.z * (float)fc.nz;
            const double cp = (vn < 0.0f) ? (double)(vn * vn) : (double)(-0.35f * vn);
            p = (double)qDyn * cp;
        }

        // Давление жидкости действует ВНУТРЬ поверхности тела (-n)
        const double w = -p * fc.area * 0.25;
        const double fx = w * fc.nx, fy = w * fc.ny, fz = w * fc.nz;
        for (int q = 0; q < 4; ++q) {
            const int nd = fc.nodes[q];
            if (nd < 0 || nd >= m.nodeCount) continue;
            pr.cfdNodalForces[(size_t)nd * 3 + 0] += fx;
            pr.cfdNodalForces[(size_t)nd * 3 + 1] += fy;
            pr.cfdNodalForces[(size_t)nd * 3 + 2] += fz;
        }
        sumFx += 4.0 * fx; sumFy += 4.0 * fy; sumFz += 4.0 * fz;
    }

    pr.cfdLoadsApplied = true;
    pr.cfdLoadTotalN = std::sqrt(sumFx * sumFx + sumFy * sumFy + sumFz * sumFz);
    caeLog(0, "FSI", "перенесено CFD-давление (%s) на %zu граней (%d в жидкости LBM), результирующая сила %.4g Н",
           hasLbm ? "поле LBM" : "оценка Cp*q", m.faces.size(), sampledLbmFaces, pr.cfdLoadTotalN);
    return true;
}

// -----------------------------------------------------
// Решение. Статус, невязка, число итераций и время — в StudyResults; сюда же
// складываются предупреждения решателя (сетка / граничные условия / сходимость).
// -----------------------------------------------------
CaeAsyncSolveState& caeAsyncSolve() {
    static CaeAsyncSolveState s;
    return s;
}

void caeFinalizeSolveResult(StudyProject& pr, bool ok, const std::string& err) {
    pr.progress = 1.0;
    pr.status = pr.results.status;
    pr.progressText = studyStatusName(pr.results.status);
    if (!err.empty()) caeLog(2, "решатель", "%s", err.c_str());
    for (const std::string& w : pr.results.warnings) {
        const char* cat = "решатель";
        if (w.find("сетк") != std::string::npos) cat = "сетка";
        else if (w.find("закреп") != std::string::npos || w.find("услов") != std::string::npos ||
                 w.find("гранич") != std::string::npos) cat = "граничные условия";
        else if (w.find("невязк") != std::string::npos || w.find("сходим") != std::string::npos ||
                 w.find("равновес") != std::string::npos) cat = "сходимость";
        caeLog(1, cat, "%s", w.c_str());
    }
    if (ok) {
        caeLog(0, "решатель", "%s: %s, итераций %d, невязка %.3e, время %.1f мс, элементов %d, узлов %d",
               studyAnalysisName(pr.analysis), studyStatusName(pr.results.status),
               pr.results.iterations, pr.results.finalResidual, pr.results.solveTimeMs,
               pr.results.elements, pr.results.nodes);
        if (pr.analysis == StudyAnalysis::LinearStatic)
            caeLog(0, "результаты", "макс. перемещение %.6g м, макс. фон Мизес %.6g Па, сумма сил %.6g Н, сумма реакций %.6g Н, энергия деформации %.6g Дж",
                   pr.results.maxDisplacement, pr.results.maxVonMises,
                   pr.results.appliedLoadSum, pr.results.reactionResultant, pr.results.strainEnergy);
        else if (pr.analysis == StudyAnalysis::Modal)
            caeLog(0, "результаты", "модальный анализ: найдено %zu мод, f1 = %.4g Гц",
                   pr.results.modalFrequenciesHz.size(),
                   pr.results.modalFrequenciesHz.empty() ? 0.0 : pr.results.modalFrequenciesHz[0]);
        else
            caeLog(0, "результаты", "температура %.6g..%.6g K, макс. тепловой поток %.6g Вт/м2, суммарный поток %.6g Вт",
                   pr.results.minTemperature, pr.results.maxTemperature,
                   pr.results.maxHeatFlux, pr.results.totalHeatRate);
        // поле по умолчанию — то, что имеет смысл для выбранного анализа
        CaeViewState& v = caeView();
        if (pr.analysis == StudyAnalysis::LinearStatic) {
            if (v.field == ResultFieldId::Temperature || v.field == ResultFieldId::HeatFluxMag ||
                v.field == ResultFieldId::HeatFluxX || v.field == ResultFieldId::HeatFluxY ||
                v.field == ResultFieldId::HeatFluxZ)
                v.field = ResultFieldId::VonMises;
        } else if (pr.analysis == StudyAnalysis::Modal) {
            v.field = ResultFieldId::DisplacementMag;
        } else {
            if (v.field != ResultFieldId::Temperature && v.field != ResultFieldId::HeatFluxMag &&
                v.field != ResultFieldId::HeatFluxX && v.field != ResultFieldId::HeatFluxY &&
                v.field != ResultFieldId::HeatFluxZ)
                v.field = ResultFieldId::Temperature;
        }
        caeApplyFieldToGeometry();
    } else {
        caeLog(2, "решатель", "расчёт не завершён: %s", studyStatusName(pr.results.status));
    }
}

bool caeSolve(bool rebuildMesh) {
    StudyProject& pr = studyProject();
    pr.status = StudySolveStatus::Preparing;
    pr.progressText = "проверка постановки";
    pr.issues = studyValidate(pr);
    int errors = 0;
    for (const StudyIssue& i : pr.issues) {
        if (i.level == StudyNodeState::Error) errors++;
        caeLog(i.level == StudyNodeState::Error ? 2 : 1, i.node.c_str(), "%s", i.text.c_str());
    }
    if (errors > 0) {
        pr.status = StudySolveStatus::Error;
        pr.results.status = StudySolveStatus::Error;
        pr.results.errorMessage = "в постановке есть ошибки — см. вкладку «Сообщения»";
        caeLog(2, "постановка", "расчёт не начат: ошибок %d", errors);
        return false;
    }
    if (!pr.geometryLoaded && !caeSyncGeometry()) {
        pr.status = StudySolveStatus::Error;
        return false;
    }
    if (rebuildMesh || !caeMesh().built) {
        pr.progressText = "построение сетки";
        if (!caeBuildMesh()) { pr.status = StudySolveStatus::Error; return false; }
    }
    pr.progress = 0.25;
    pr.status = StudySolveStatus::Running;
    pr.progressText = (pr.analysis == StudyAnalysis::LinearStatic)
                          ? "решение статической задачи"
                          : (pr.analysis == StudyAnalysis::Modal ? "модальный анализ" : "решение тепловой задачи");

    std::string err;
    bool ok = false;
    try {
    if (pr.analysis == StudyAnalysis::LinearStatic)
        ok = femSolveLinearStatic(caeMesh(), pr, pr.results, err);
    else if (pr.analysis == StudyAnalysis::SteadyThermal)
        ok = femSolveSteadyThermal(caeMesh(), pr, pr.results, err);
    else if (pr.analysis == StudyAnalysis::Modal)
        ok = femSolveModal(caeMesh(), pr, pr.results, err);
    else {
        err = "этот тип анализа не реализован (см. документацию: следующие этапы)";
        caeLog(2, "анализ", "%s", err.c_str());
        pr.results.status = StudySolveStatus::Error;
        pr.results.valid = false;
        pr.results.errorMessage = err;
    }
    } catch (const std::bad_alloc&) {
        ok = false;
        err = "не хватило памяти на расчёт такой сетки — уменьшите разрешение или предел сетки";
        pr.results.clear();
        pr.results.status = StudySolveStatus::Error;
        pr.results.errorMessage = err;
        caeLog(2, "решатель", "%s", err.c_str());
    } catch (const std::exception& e) {
        ok = false;
        err = std::string("расчёт прерван исключением: ") + e.what();
        pr.results.clear();
        pr.results.status = StudySolveStatus::Error;
        pr.results.errorMessage = err;
        caeLog(2, "решатель", "%s", err.c_str());
    }
    caeFinalizeSolveResult(pr, ok, err);
    return ok;
}

void caeSolveCancel() {
    CaeAsyncSolveState& st = caeAsyncSolve();
    if (st.running.load(std::memory_order_relaxed)) {
        st.cancelRequested.store(true, std::memory_order_relaxed);
        caeLog(1, "решатель", "запрошена отмена расчёта...");
    }
}

void caePollAsyncSolve() {
    CaeAsyncSolveState& st = caeAsyncSolve();
    StudyProject& pr = studyProject();
    if (st.running.load(std::memory_order_relaxed)) {
        pr.progress = 0.1 + 0.85 * st.progress.load(std::memory_order_relaxed);
    }
    if (!st.finished.exchange(false, std::memory_order_acq_rel)) return;
    if (st.worker.joinable()) st.worker.join();
    pr.results = std::move(st.pendingResults);
    caeFinalizeSolveResult(pr, st.lastOk, st.errMsg);
}

bool caeSolveStartAsync(bool rebuildMesh) {
    CaeAsyncSolveState& st = caeAsyncSolve();
    caePollAsyncSolve();
    if (st.running.load(std::memory_order_relaxed)) return false;
    if (st.worker.joinable()) st.worker.join();

    StudyProject& pr = studyProject();
    pr.status = StudySolveStatus::Preparing;
    pr.progressText = "проверка постановки";
    pr.issues = studyValidate(pr);
    int errors = 0;
    for (const StudyIssue& i : pr.issues) {
        if (i.level == StudyNodeState::Error) errors++;
        caeLog(i.level == StudyNodeState::Error ? 2 : 1, i.node.c_str(), "%s", i.text.c_str());
    }
    if (errors > 0) {
        pr.status = StudySolveStatus::Error;
        pr.results.status = StudySolveStatus::Error;
        pr.results.errorMessage = "в постановке есть ошибки — см. вкладку «Сообщения»";
        caeLog(2, "постановка", "расчёт не начат: ошибок %d", errors);
        return false;
    }
    if (!pr.geometryLoaded && !caeSyncGeometry()) {
        pr.status = StudySolveStatus::Error;
        return false;
    }
    if (rebuildMesh || !caeMesh().built) {
        pr.progressText = "построение сетки";
        if (!caeBuildMesh()) { pr.status = StudySolveStatus::Error; return false; }
    }
    if (pr.analysis != StudyAnalysis::LinearStatic &&
        pr.analysis != StudyAnalysis::SteadyThermal &&
        pr.analysis != StudyAnalysis::Modal) {
        return caeSolve(false);
    }

    pr.progress = 0.1;
    pr.status = StudySolveStatus::Running;
    pr.progressText = (pr.analysis == StudyAnalysis::LinearStatic)
                          ? "решение статической задачи"
                          : (pr.analysis == StudyAnalysis::Modal ? "модальный анализ" : "решение тепловой задачи");

    st.cancelRequested.store(false, std::memory_order_relaxed);
    st.finished.store(false, std::memory_order_relaxed);
    st.progress.store(0.0, std::memory_order_relaxed);
    st.running.store(true, std::memory_order_relaxed);
    st.errMsg.clear();
    st.pendingResults.clear();

    // Копия входных параметров для фонового потока (без гонок с UI)
    StudyProject snapPr = pr;
    snapPr.results.clear();
    const FemMesh snapMesh = caeMesh();

    st.worker = std::thread([snapMesh, snapPr]() mutable {
        CaeAsyncSolveState& s = caeAsyncSolve();
        double prog = 0.0;
        std::string err;
        bool ok = false;
        // Обновляем атомарный прогресс через периодическое чтение нельзя из femPCG напрямую без double*,
        // поэтому передаём указатель на локальный prog и синхронизируем после шага; для PCG делаем
        // лёгкий адаптер прямо через &prog, а UI читает из s.progress через лёгкую обёртку.
        try {
            struct ProgressProxy {
                std::atomic<bool> stop{false};
                std::thread ticker;
                ProgressProxy(double& p, std::atomic<double>& out) {
                    ticker = std::thread([&p, &out, this]() {
                        while (!stop.load(std::memory_order_relaxed)) {
                            out.store(p, std::memory_order_relaxed);
                            std::this_thread::sleep_for(std::chrono::milliseconds(40));
                        }
                        out.store(p, std::memory_order_relaxed);
                    });
                }
                ~ProgressProxy() { stop.store(true, std::memory_order_relaxed); if (ticker.joinable()) ticker.join(); }
            } proxy(prog, s.progress);

            if (snapPr.analysis == StudyAnalysis::LinearStatic)
                ok = femSolveLinearStatic(snapMesh, snapPr, s.pendingResults, err, &s.cancelRequested, &prog);
            else if (snapPr.analysis == StudyAnalysis::SteadyThermal)
                ok = femSolveSteadyThermal(snapMesh, snapPr, s.pendingResults, err, &s.cancelRequested, &prog);
            else if (snapPr.analysis == StudyAnalysis::Modal)
                ok = femSolveModal(snapMesh, snapPr, s.pendingResults, err, &s.cancelRequested, &prog);
        } catch (const std::bad_alloc&) {
            ok = false;
            err = "не хватило памяти на расчёт такой сетки — уменьшите разрешение или предел сетки";
            s.pendingResults.clear();
            s.pendingResults.status = StudySolveStatus::Error;
            s.pendingResults.errorMessage = err;
        } catch (const std::exception& e) {
            ok = false;
            err = std::string("расчёт прерван исключением: ") + e.what();
            s.pendingResults.clear();
            s.pendingResults.status = StudySolveStatus::Error;
            s.pendingResults.errorMessage = err;
        }
        s.lastOk = ok;
        s.errMsg = std::move(err);
        s.running.store(false, std::memory_order_relaxed);
        s.finished.store(true, std::memory_order_release);
    });
    return true;
}

// -----------------------------------------------------
// Отображение поля на геометрии. Цвет каждой вершины модели — значение поля в её
// точке (трилинейная интерполяция по узлам сетки МКЭ), рамп — тот же, что у карты
// давления, поэтому внешний вид результатов и CFD согласован.
// Вершины вне тела красятся нейтрально: экстраполировать поле в пустоту нельзя.
// -----------------------------------------------------
bool caeApplyFieldToGeometry() {
    CaeViewState& v = caeView();
    const FemMesh& m = caeMesh();
    const StudyProject& pr = studyProject();
    caeColorOverride = false;
    if (!v.colorGeometry) { updateVertexColors(); return false; }
    // Каждый отказ обязан называть причину. Раньше функция просто возвращала false
    // (или, что хуже, красила всю модель в цвет «вне тела» и возвращала true, если
    // выбранное поле в этих результатах не считается), а интерфейс молчал.
    if (!m.built || !pr.results.valid) {
        caeLog(1, "отображение", "раскраска по полю не применена: %s",
               !m.built ? "нет объёмной сетки" : "нет результатов расчёта");
        return false;
    }
    const std::vector<double>* data = resultFieldData(pr.results, v.field);
    if (!data) {
        caeLog(2, "отображение",
               "поле «%s» в этих результатах не считается — раскраска не применена; "
               "выберите другое поле или включите его в настройках решателя",
               resultFieldName(v.field));
        return false;
    }
    const size_t nVert = g_vertices.size() / 3;
    if (nVert == 0) {
        caeLog(1, "отображение", "раскраска по полю не применена: у модели нет вершин");
        return false;
    }
    if (g_vertexColors.size() != nVert * 3) {
        try { g_vertexColors.assign(nVert * 3, 0.6f); }
        catch (...) {
            caeLog(2, "отображение", "не удалось выделить буфер цветов вершин на %zu значений",
                   nVert * 3);
            return false;
        }
    }
    v.scale.field = v.field;
    const bool symmetric = (v.field == ResultFieldId::StressXX || v.field == ResultFieldId::StressYY ||
                            v.field == ResultFieldId::StressZZ || v.field == ResultFieldId::StressXY ||
                            v.field == ResultFieldId::StressXZ || v.field == ResultFieldId::StressYZ ||
                            v.field == ResultFieldId::Ux || v.field == ResultFieldId::Uy ||
                            v.field == ResultFieldId::Uz || v.field == ResultFieldId::HeatFluxX ||
                            v.field == ResultFieldId::HeatFluxY || v.field == ResultFieldId::HeatFluxZ);
    resultScaleUpdate(v.scale, pr.results, symmetric || v.legendSymmetric);

    // значения для вершин, у которых поле не определено (вне тела)
    int outside = 0;
#ifdef _OPENMP
    #pragma omp parallel for reduction(+:outside)
#endif
    for (long long i = 0; i < (long long)nVert; ++i) {
        double val = 0.0;
        const bool got = data ? femSampleField(m, *data,
                                               (double)g_vertices[3*i], (double)g_vertices[3*i+1],
                                               (double)g_vertices[3*i+2], val) : false;
        glm::vec3 col(0.62f, 0.62f, 0.66f);
        if (got) {
            col = pressureColorInRange((float)val, (float)v.scale.lo, (float)v.scale.hi);
        } else {
            outside++;
        }
        if (!std::isfinite(col.x) || !std::isfinite(col.y) || !std::isfinite(col.z))
            col = glm::vec3(0.5f);
        g_vertexColors[3*i]   = col.x;
        g_vertexColors[3*i+1] = col.y;
        g_vertexColors[3*i+2] = col.z;
    }
    if (outside > 0 && (long long)outside == (long long)nVert) {
        caeLog(1, "отображение", "ни одна вершина модели не попала в расчётную область — проверьте, что геометрия синхронизирована");
    }
    // цвета готовы: загружаем их в VBO, минуя пересчёт карты Cp
    caeColorOverride = true;
    uploadVertexColorsToGPU();
    showPressure = false;   // карта Cp и поле МКЭ — разные величины, не смешиваем
    return true;
}

// -----------------------------------------------------
// Исследование сходимости по сетке: одно и то же на трёх разрешениях. Программа
// не заявляет точность, которой не проверяла, — она показывает, как меняется
// ключевая величина, и пользователь видит, сошёлся ли результат.
// -----------------------------------------------------
void caeRunMeshConvergence() {
    StudyProject& pr = studyProject();
    CaeViewState& v = caeView();
    v.convergence.clear();
    if (!pr.geometryLoaded && !caeSyncGeometry()) return;
    const int base = pr.mesh.resolution;
    const int tries[3] = {
        std::max(4, base / 2),
        base,
        std::min(pr.mesh.resolutionCap, base + base / 2)
    };
    caeLog(0, "сходимость", "исследование сходимости: разрешения %d / %d / %d", tries[0], tries[1], tries[2]);
    FemMesh backup = caeMesh();
    StudyResults backupRes = pr.results;
    const StudySolveStatus backupStatus = pr.status;
    for (int k = 0; k < 3; ++k) {
        pr.mesh.resolution = tries[k];
        if (!caeBuildMesh()) { caeLog(2, "сходимость", "разрешение %d: сетка не построилась", tries[k]); continue; }
        std::string err;
        StudyResults res;
        bool ok = false;
        try {
            ok = (pr.analysis == StudyAnalysis::LinearStatic)
                     ? femSolveLinearStatic(caeMesh(), pr, res, err)
                     : femSolveSteadyThermal(caeMesh(), pr, res, err);
        } catch (const std::bad_alloc&) {
            err = "не хватило памяти на это разрешение";
            caeLog(2, "сходимость", "разрешение %d: %s", tries[k], err.c_str());
        } catch (const std::exception& e) {
            err = std::string("расчёт прерван исключением: ") + e.what();
            caeLog(2, "сходимость", "разрешение %d: %s", tries[k], err.c_str());
        }
        CaeViewState::MeshPoint mp;
        mp.resolution = tries[k];
        mp.elements = res.elements;
        mp.nodes = res.nodes;
        mp.iterations = res.iterations;
        mp.residual = res.finalResidual;
        mp.timeMs = res.solveTimeMs;
        mp.maxValue = ok ? ((pr.analysis == StudyAnalysis::LinearStatic) ? res.maxDisplacement : res.maxTemperature)
                         : 0.0;
        v.convergence.push_back(mp);
        caeLog(ok ? 0 : 2, "сходимость", "разрешение %d: элементов %d, узлов %d, итераций %d, невязка %.2e, время %.1f мс, %s %.6g %s",
               tries[k], mp.elements, mp.nodes, mp.iterations, mp.residual, mp.timeMs,
               (pr.analysis == StudyAnalysis::LinearStatic) ? "макс. перемещение" : "макс. температура",
               mp.maxValue,
               (pr.analysis == StudyAnalysis::LinearStatic) ? unitNameLength(pr.units) : unitNameTemp(pr.units));
        if (!ok && !err.empty()) caeLog(2, "сходимость", "разрешение %d: %s", tries[k], err.c_str());
    }
    // возвращаем рабочее состояние, чтобы пользователь не потерял основной расчёт
    pr.mesh.resolution = base;
    caeMesh() = backup;
    pr.results = backupRes;
    pr.status = backupStatus;
    v.statusLine = "исследование сходимости завершено";
}

// -----------------------------------------------------
// Экспорт: CSV с результатами и текстовый отчёт. Пути задаёт пользователь через
// нативный диалог сохранения (или вводом пути в модальном окне, если диалог
// недоступен в этой сборке).
// -----------------------------------------------------
bool caeExportCSV() {
    StudyProject& pr = studyProject();
    if (!pr.results.valid) { caeLog(2, "экспорт", "нет результатов для экспорта — сначала выполните расчёт"); return false; }
    std::vector<ResultFieldId> fields;
    if (pr.analysis == StudyAnalysis::LinearStatic)
        fields = { ResultFieldId::DisplacementMag, ResultFieldId::Ux, ResultFieldId::Uy, ResultFieldId::Uz,
                   ResultFieldId::VonMises, ResultFieldId::StressXX, ResultFieldId::StressYY,
                   ResultFieldId::StressZZ, ResultFieldId::StressXY };
    else
        fields = { ResultFieldId::Temperature, ResultFieldId::HeatFluxMag,
                   ResultFieldId::HeatFluxX, ResultFieldId::HeatFluxY, ResultFieldId::HeatFluxZ };
    std::string path = saveFileDialogNative("Aeros-CAE-results.csv");
    if (path.empty()) { caeLog(1, "экспорт", "файл CSV не выбран — экспорт отменён"); return false; }
    std::string err;
    if (!resultExportCSV(caeMesh(), pr, fields, path, err)) {
        caeLog(2, "экспорт", "не удалось записать CSV: %s", err.c_str());
        return false;
    }
    caeLog(0, "экспорт", "результаты сохранены в CSV: %s (полей %zu, узлов %d, единицы СИ)",
           path.c_str(), fields.size(), caeMesh().nodeCount);
    return true;
}

bool caeExportReport() {
    StudyProject& pr = studyProject();
    std::string path = saveFileDialogNative("Aeros-CAE-report.txt");
    if (path.empty()) { caeLog(1, "экспорт", "файл отчёта не выбран — экспорт отменён"); return false; }
    const std::string text = studyBuildReport(pr, caeMesh());
    std::ofstream f(path);
    if (!f) { caeLog(2, "экспорт", "не удалось открыть файл отчёта для записи"); return false; }
    f << text;
    if (!f.good()) { caeLog(2, "экспорт", "ошибка записи отчёта"); return false; }
    caeLog(0, "экспорт", "отчёт сохранён: %s (%zu байт)", path.c_str(), text.size());
    return true;
}

bool caeExportHtmlReport() {
    StudyProject& pr = studyProject();
    std::string path = saveFileDialogNative("Aeros-Report.html");
    if (path.empty()) { caeLog(1, "экспорт", "файл HTML-отчёта не выбран — экспорт отменён"); return false; }

    HtmlReportCfdSummary cfd;
    cfd.hasModel = !g_vertices.empty();
    cfd.modelName = aeroModelPath.empty() ? std::string("Active Model") : aeroModelPath;
    cfd.vertexCount = modelVertexCount;
    cfd.boundsMin = minBB;
    cfd.boundsMax = maxBB;

    cfd.flowSpeed = flowSpeed;
    cfd.azimuthDeg = flowAzimuth;
    cfd.elevationDeg = flowElevation;
    cfd.airDensity = airDensity;
    cfd.airTempK = airTemperature;
    cfd.airPressurePa = airPressure;
    cfd.reynolds = (lbmInitialized && lbmReynolds > 0.0f) ? lbmReynolds : aeroReNumber;
    const float sos = (speedOfSound > 1.0f) ? speedOfSound : 340.3f;
    cfd.mach = std::fabs(flowSpeed) / sos;

    cfd.lbmReady = lbmInitialized;
    cfd.lbmNx = lbmNx; cfd.lbmNy = lbmNy; cfd.lbmNz = lbmNz;
    cfd.lbmSteps = lbmCurrentStep;
    cfd.lbmResRho = lbmResidualRho;
    cfd.lbmResU = lbmResidualU;
    cfd.dragN = dragMagnitude;
    cfd.liftN = liftMagnitude;
    cfd.momentNm = momentMagnitude;
    cfd.clCd = liftToDragRatio;
    cfd.refArea = (aeroRefArea > 1e-6f && std::isfinite(aeroRefArea)) ? aeroRefArea : 1.0f;
    const float qInf = 0.5f * ((airDensity > 1e-4f) ? airDensity : 1.225f) *
                       std::max(flowSpeed * flowSpeed, 1e-4f);
    const float denom = qInf * cfd.refArea;
    cfd.cd = (denom > 1e-6f) ? (dragMagnitude / denom) : 0.0f;
    cfd.cl = (denom > 1e-6f) ? (liftMagnitude / denom) : 0.0f;
    cfd.cpCenter = centerOfPressure;

    if (cfd.hasModel) cfd.meshAudit = meshDoctorAnalyze(g_vertices);
    cfd.probes = aeroProbeState().pinned;

    const int nTl = timelapseFrameCount();
    if (nTl >= 2) {
        const int step = std::max(1, nTl / 120);
        for (int i = 0; i < nTl; i += step) {
            TLFrame tf;
            if (timelapseGetFrame(i, &tf)) {
                const float dMag = std::sqrt(tf.drag[0] * tf.drag[0] +
                                             tf.drag[1] * tf.drag[1] +
                                             tf.drag[2] * tf.drag[2]);
                cfd.convergenceSeries.push_back(dMag);
            }
        }
    }

    if (!writeEngineeringHtmlReportFile(path, cfd, &pr, &caeMesh(), AEROS_VERSION_STRING)) {
        caeLog(2, "экспорт", "не удалось сохранить HTML-отчёт: %s", path.c_str());
        return false;
    }
    caeLog(0, "экспорт", "инженерный HTML-отчёт сохранён: %s", path.c_str());
    return true;
}

// v1.35.0 — сохранение по известному пути: нужно автосохранению и экспорту без
// диалога (диалог при каждом автосохранении — это не автосохранение).
bool caeSaveStudyPath(const std::string& path) {
    if (path.empty()) return false;
    StudyProject& pr = studyProject();
    if (!studySaveProject(pr, path)) {
        caeLog(2, "проект", "не удалось сохранить исследование: %s", path.c_str());
        return false;
    }
    pr.projectPath = path;
    recentfiles::add(path, recentfiles::studiesPath(), 6);
    return true;
}

bool caeSaveStudy() {
    std::string path = saveFileDialogNative("Aeros-Study.aerosproj");
    if (path.empty()) { caeLog(1, "проект", "файл не выбран — сохранение отменено"); return false; }
    if (!caeSaveStudyPath(path)) return false;
    caeLog(0, "проект", "исследование сохранено: %s", path.c_str());
    return true;
}

// v1.35.0 — загрузка по известному пути: стартовый экран (недавние
// исследования) и drag&drop не должны открывать диалог выбора файла.
bool caeLoadStudyPath(const std::string& path) {
    if (path.empty()) { caeLog(1, "проект", "пустой путь к исследованию"); return false; }
    StudyProject& pr = studyProject();
    if (!studyLoadProject(pr, path)) { caeLog(2, "проект", "не удалось загрузить исследование: %s", path.c_str()); return false; }
    pr.projectPath = path;
    pr.results.clear();
    pr.status = StudySolveStatus::NotStarted;
    caeMesh() = FemMesh();
    recentfiles::add(path, recentfiles::studiesPath(), 6);
    caeLog(0, "проект", "исследование загружено: %s (материалов %zu, условий %zu, анализ: %s)",
           path.c_str(), pr.materials.size(), pr.loads.size(), studyAnalysisName(pr.analysis));
    pr.issues = studyValidate(pr);
    return true;
}

bool caeLoadStudy() {
    std::string path = openFileDialog();
    if (path.empty()) { caeLog(1, "проект", "файл не выбран — загрузка отменена"); return false; }
    return caeLoadStudyPath(path);
}

// -----------------------------------------------------
// v1.35.0 — АВТОСОХРАНЕНИЕ ИССЛЕДОВАНИЯ
//
// Зачем. Расчёт МКЭ и настройка нагрузок — это десятки минут работы, а
// сохранялось всё только вручную: закрытие окна или сбой означали потерю.
// Автосохранение пишет проект в отдельный файл рядом с программой каждые
// 5 минут, но только когда есть что сохранять (загружена геометрия).
// Пользовательский файл оно НЕ перезаписывает: иначе «авто» затирало бы
// осознанно сохранённую версию.
//
// Восстановление — на стартовом экране («Восстановить автосохранение»).
// -----------------------------------------------------
const char* caeAutosavePath() { return "aeros_autosave.aerosproj"; }

// Возвращает true, если файл автосохранения записан.
bool caeAutosaveNow() {
    StudyProject& pr = studyProject();
    if (!pr.geometryLoaded) return false;
    if (!studySaveProject(pr, caeAutosavePath())) {
        caeLog(2, "проект", "автосохранение не удалось: %s", caeAutosavePath());
        return false;
    }
    caeLog(0, "проект", "автосохранение записано: %s", caeAutosavePath());
    return true;
}

// Тик вызывается каждый кадр; сохраняет не чаще раза в 5 минут.
void caeAutosaveTick(bool enabled, float intervalSeconds) {
    if (!enabled) return;
    static double last = 0.0;
    const double now = ImGui::GetTime();
    if (now < last) last = now;                 // защита от перезапуска таймера
    if (now - last < (double)intervalSeconds) return;
    last = now;
    caeAutosaveNow();
}

// Удалить файл автосохранения (после явного сохранения проекта).
void caeAutosaveClear() {
    std::remove(caeAutosavePath());
}

bool caeOpenModelPath(const std::string& path) {
    if (path.empty()) return false;
    if (!loadModel(path)) {
        caeLog(2, "геометрия", "не удалось загрузить модель: %s", path.c_str());
        return false;
    }
    recentfiles::add(path, recentfiles::defaultPath(), 6);
    caeLog(0, "геометрия", "модель загружена: %s (вершин %d)", path.c_str(), modelVertexCount);
    return true;
}

bool caeLoadDemoBody(int kind) {
    if (!loadDemoBody(kind)) {
        caeLog(2, "геометрия", "не удалось построить демо-тело (вид %d)", kind);
        return false;
    }
    const char* name = (currentLanguage == Language::Russian)
                           ? demogeom::nameRu((demogeom::Body)kind)
                           : demogeom::nameEn((demogeom::Body)kind);
    caeLog(0, "геометрия", "загружено демо-тело «%s» (%d вершин)", name, modelVertexCount);
    return true;
}

