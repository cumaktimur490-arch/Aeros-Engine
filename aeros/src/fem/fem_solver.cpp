// =====================================================
// Aeros CAE — решатели МКЭ: PCG, линейная статика, теплопередача и модальный анализ.
// =====================================================
#include "../fem_solver.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>

int femPCG(const FemOperator& op,
           const std::vector<double>& diag,
           const std::vector<double>& f,
           const std::vector<char>& fixed,
           std::vector<double>& u,
           const StudySolverSettings& st,
           std::vector<double>& history,
           double& finalRel,
           bool& converged,
           std::atomic<bool>* cancelFlag,
           double* progressOut,
           FemPCGScratch* extScratch)
{
    const int n = (int)f.size();
    converged = false;
    finalRel = 1.0;
    history.clear();
    bool tolFixed = false;
    const double tol = femSafeRelTolerance(st, tolFixed);
    (void)tolFixed;
    FemPCGScratch localScratch;
    FemPCGScratch& sc = extScratch ? *extScratch : localScratch;
    sc.ensure(n);
    double* r = sc.r.data();
    double* z = sc.z.data();
    double* p = sc.p.data();
    double* Kp = sc.Kp.data();
    double* invD = sc.invDiag.data();

    double fnorm2 = 0.0;
    for (int i = 0; i < n; ++i) {
        fnorm2 += f[i] * f[i];
        invD[i] = (!fixed[i] && st.jacobiPrecond && diag[i] > 0.0) ? (1.0 / diag[i]) : (fixed[i] ? 0.0 : 1.0);
    }
    double fnorm = std::sqrt(fnorm2);
    if (!(fnorm > 0.0)) fnorm = 1.0;

    op.apply(u, sc.Kp);
    double rz = 0.0, rn0 = 0.0;
    for (int i = 0; i < n; ++i) {
        const double ri = fixed[i] ? 0.0 : (f[i] - Kp[i]);
        const double zi = ri * invD[i];
        r[i] = ri;
        z[i] = zi;
        p[i] = zi;
        rz += ri * zi;
        rn0 += ri * ri;
    }

    double rnorm = std::sqrt(rn0);
    finalRel = rnorm / fnorm;
    history.push_back(finalRel);

    const int maxIt = st.maxIterations > 0 ? st.maxIterations : 1000;
    int it = 0;
    for (; it < maxIt; ++it) {
        if (cancelFlag && (it % 8) == 0 && cancelFlag->load(std::memory_order_relaxed)) break;
        if (progressOut && (it % 16) == 0) *progressOut = (double)it / (double)maxIt;
        if (finalRel <= tol) { converged = true; break; }
        op.apply(sc.p, sc.Kp);
        double pKp = 0.0;
        for (int i = 0; i < n; ++i) pKp += p[i] * Kp[i];
        if (!(pKp > 0.0)) break;
        const double alpha = rz / pKp;
        if (!std::isfinite(alpha)) break;
        double rzNew = 0.0, rn = 0.0;
        for (int i = 0; i < n; ++i) {
            if (fixed[i]) { r[i] = 0.0; z[i] = 0.0; continue; }
            u[i] += alpha * p[i];
            const double ri = r[i] - alpha * Kp[i];
            const double zi = ri * invD[i];
            r[i] = ri;
            z[i] = zi;
            rzNew += ri * zi;
            rn += ri * ri;
        }
        rnorm = std::sqrt(rn);
        finalRel = rnorm / fnorm;
        if ((it % 5) == 0 || it == maxIt - 1) history.push_back(finalRel);
        if (!(rzNew > 0.0) || !std::isfinite(rzNew)) break;
        const double beta = rzNew / (rz > 0.0 ? rz : 1.0);
        rz = rzNew;
        for (int i = 0; i < n; ++i) p[i] = fixed[i] ? 0.0 : (z[i] + beta * p[i]);
    }
    if (finalRel <= tol) converged = true;
    return it;
}

bool femSolveLinearStatic(const FemMesh& mesh, const StudyProject& pr,
                          StudyResults& res, std::string& err,
                          std::atomic<bool>* cancelFlag,
                          double* progressOut) {
    res.clear();
    res.analysis = StudyAnalysis::LinearStatic;
    err.clear();
    if (!mesh.built || mesh.elemCount <= 0) {
        err = "нет объёмной сетки — постройте её";
        res.status = StudySolveStatus::Error;
        res.errorMessage = err;
        return false;
    }

    FemOperator op;
    FemSystemSetup sys;
    res.status = StudySolveStatus::Preparing;
    if (!femSetupSystem(mesh, pr, false, op, sys, err)) {
        res.status = StudySolveStatus::Error; res.errorMessage = err; return false;
    }

    const int ndof = op.ndof;
    if (ndof <= 0) {
        err = "в задаче нет степеней свободы";
        res.status = StudySolveStatus::Error; res.errorMessage = err; return false;
    }

    long long nFixed = 0;
    for (int i = 0; i < ndof; ++i) if (sys.fixed[i]) nFixed++;
    if (nFixed == 0) {
        err = "тело не закреплено: матрица жёсткости сингулярна";
        res.status = StudySolveStatus::Error; res.errorMessage = err; return false;
    }
    if (mesh.components > 1) {
        std::vector<char> compFixed((size_t)mesh.components, 0);
        int nodes[8];
        for (int e = 0; e < mesh.elemCount; ++e) {
            mesh.elemNodesByIdx(e, nodes);
            const int c = mesh.elemComponent[(size_t)e];
            if (c < 0) continue;
            for (int a = 0; a < 8; ++a)
                for (int comp = 0; comp < 3; ++comp)
                    if (sys.fixed[(size_t)nodes[a]*3 + comp]) compFixed[(size_t)c] = 1;
        }
        for (int c = 0; c < mesh.components; ++c) {
            if (!compFixed[(size_t)c]) {
                char b[192];
                std::snprintf(b, sizeof(b), "часть тела №%d не закреплена — система сингулярна", c + 1);
                err = b;
                res.status = StudySolveStatus::Error; res.errorMessage = err; return false;
            }
        }
    }

    std::vector<double> u((size_t)ndof, 0.0);
    for (int i = 0; i < ndof; ++i) if (sys.fixed[i]) u[(size_t)i] = sys.prescribed[(size_t)i];

    res.status = StudySolveStatus::Running;
    const auto t0 = std::chrono::steady_clock::now();
    bool conv = false;
    double finalRel = 1.0;
    const int iters = femPCG(op, sys.diag, sys.f, sys.fixed, u, pr.solver,
                             res.residualHistory, finalRel, conv, cancelFlag, progressOut);
    const auto t1 = std::chrono::steady_clock::now();

    if (cancelFlag && cancelFlag->load(std::memory_order_relaxed)) {
        res.status = StudySolveStatus::Error;
        err = "расчёт отменён пользователем";
        res.errorMessage = err;
        return false;
    }

    res.nodes = mesh.nodeCount; res.elements = mesh.elemCount; res.dofs = ndof;
    res.iterations = iters;
    res.finalResidual = finalRel;
    res.initialResidual = res.residualHistory.empty() ? finalRel : res.residualHistory.front();
    res.solveTimeMs = std::chrono::duration<double, std::milli>(t1 - t0).count();
    res.volumeM3 = mesh.volume;
    res.massKg = mesh.massKg;
    res.appliedLoadSum = sys.appliedLoadSum;
    res.warnings.insert(res.warnings.end(), sys.warnings.begin(), sys.warnings.end());
    {
        bool tolFixed = false;
        const double tolUsed = femSafeRelTolerance(pr.solver, tolFixed);
        if (tolFixed) {
            char tb[224];
            std::snprintf(tb, sizeof(tb),
                          "допуск сходимости %.3g вне диапазона (0; 1) — использован %.1g",
                          pr.solver.relTolerance, tolUsed);
            res.warnings.push_back(tb);
        }
    }

    if (conv) res.status = StudySolveStatus::Converged;
    else {
        res.status = StudySolveStatus::NotConverged;
        char b[256];
        std::snprintf(b, sizeof(b),
                      "сходимость не достигнута за %d итераций: остаточная невязка %.3e (допуск %.1e)",
                      iters, finalRel, pr.solver.relTolerance);
        res.errorMessage = b;
        res.warnings.push_back(b);
    }

    res.ux.assign((size_t)mesh.nodeCount, 0.0);
    res.uy.assign((size_t)mesh.nodeCount, 0.0);
    res.uz.assign((size_t)mesh.nodeCount, 0.0);
    res.maxDisplacement = 0.0;
    for (int nd = 0; nd < mesh.nodeCount; ++nd) {
        const double a = u[(size_t)nd*3+0], b = u[(size_t)nd*3+1], c = u[(size_t)nd*3+2];
        res.ux[(size_t)nd] = a; res.uy[(size_t)nd] = b; res.uz[(size_t)nd] = c;
        const double m = std::sqrt(a*a + b*b + c*c);
        if (m > res.maxDisplacement) res.maxDisplacement = m;
    }
    const StudyMaterial& mat = pr.material();
    if (pr.solver.vonMises) femNodalStresses(mesh, mat.youngE, mat.poisson, u, res);
    if (pr.solver.reactions) femReactions(op, u, sys.f, sys.fixed, res);
    res.strainEnergy = femStrainEnergy(op, u);
    res.valid = (res.status == StudySolveStatus::Converged);

    {
        double fx = 0, fy = 0, fz = 0;
        for (int i = 0; i < ndof; ++i) {
            if (sys.fixed[i]) continue;
            const int c = i % 3;
            if (c == 0) fx += sys.f[(size_t)i];
            else if (c == 1) fy += sys.f[(size_t)i];
            else fz += sys.f[(size_t)i];
        }
        double rx = 0, ry = 0, rz = 0;
        for (size_t i = 0; i < res.rx.size(); ++i) { rx += res.rx[i]; ry += res.ry[i]; rz += res.rz[i]; }
        const double appl = std::sqrt(fx*fx + fy*fy + fz*fz);
        const double reac = std::sqrt(rx*rx + ry*ry + rz*rz);
        const double imbalance = (appl > 0.0) ? std::fabs(reac - appl) / appl : 0.0;
        if (appl > 0.0 && imbalance > 0.02) {
            char b[256];
            std::snprintf(b, sizeof(b),
                          "нарушено равновесие: сумма реакций %.6g Н против приложенных %.6g Н (расхождение %.1f%%)",
                          reac, appl, imbalance * 100.0);
            res.warnings.push_back(b);
        }
    }
    return res.status == StudySolveStatus::Converged;
}

bool femSolveSteadyThermal(const FemMesh& mesh, const StudyProject& pr,
                           StudyResults& res, std::string& err,
                           std::atomic<bool>* cancelFlag,
                           double* progressOut) {
    res.clear();
    res.analysis = StudyAnalysis::SteadyThermal;
    err.clear();
    if (!mesh.built || mesh.elemCount <= 0) {
        err = "нет объёмной сетки — постройте её";
        res.status = StudySolveStatus::Error;
        res.errorMessage = err;
        return false;
    }

    FemOperator op;
    FemSystemSetup sys;
    res.status = StudySolveStatus::Preparing;
    if (!femSetupSystem(mesh, pr, true, op, sys, err)) {
        res.status = StudySolveStatus::Error; res.errorMessage = err; return false;
    }
    const int ndof = op.ndof;
    long long nFixed = 0;
    for (int i = 0; i < ndof; ++i) if (sys.fixed[i]) nFixed++;
    if (nFixed == 0) {
        err = "нет заданной температуры (условия Дирихле): стационарное решение не единственно";
        res.status = StudySolveStatus::Error; res.errorMessage = err; return false;
    }

    std::vector<double> u((size_t)ndof, 0.0);
    for (int i = 0; i < ndof; ++i) if (sys.fixed[i]) u[(size_t)i] = sys.prescribed[(size_t)i];

    res.status = StudySolveStatus::Running;
    const auto t0 = std::chrono::steady_clock::now();
    bool conv = false;
    double finalRel = 1.0;
    const int iters = femPCG(op, sys.diag, sys.f, sys.fixed, u, pr.solver,
                             res.residualHistory, finalRel, conv, cancelFlag, progressOut);
    const auto t1 = std::chrono::steady_clock::now();

    if (cancelFlag && cancelFlag->load(std::memory_order_relaxed)) {
        res.status = StudySolveStatus::Error;
        err = "расчёт отменён пользователем";
        res.errorMessage = err;
        return false;
    }

    res.nodes = mesh.nodeCount; res.elements = mesh.elemCount; res.dofs = ndof;
    res.iterations = iters;
    res.finalResidual = finalRel;
    res.initialResidual = res.residualHistory.empty() ? finalRel : res.residualHistory.front();
    res.solveTimeMs = std::chrono::duration<double, std::milli>(t1 - t0).count();
    res.volumeM3 = mesh.volume;
    res.massKg = mesh.massKg;
    res.warnings.insert(res.warnings.end(), sys.warnings.begin(), sys.warnings.end());
    {
        bool tolFixed = false;
        const double tolUsed = femSafeRelTolerance(pr.solver, tolFixed);
        if (tolFixed) {
            char tb[224];
            std::snprintf(tb, sizeof(tb),
                          "допуск сходимости %.3g вне диапазона (0; 1) — использован %.1g",
                          pr.solver.relTolerance, tolUsed);
            res.warnings.push_back(tb);
        }
    }

    if (conv) res.status = StudySolveStatus::Converged;
    else {
        res.status = StudySolveStatus::NotConverged;
        char b[256];
        std::snprintf(b, sizeof(b), "сходимость не достигнута за %d итераций: невязка %.3e (допуск %.1e)",
                      iters, finalRel, pr.solver.relTolerance);
        res.errorMessage = b;
        res.warnings.push_back(b);
    }

    res.temperature = u;
    res.minTemperature = res.maxTemperature = u.empty() ? 0.0 : u[0];
    for (size_t i = 0; i < u.size(); ++i) {
        if (u[i] < res.minTemperature) res.minTemperature = u[i];
        if (u[i] > res.maxTemperature) res.maxTemperature = u[i];
    }
    femNodalHeatFlux(mesh, pr.material().conductivity, u, res);
    femHeatReactions(op, u, sys.f, sys.fixed, res);
    res.heatRateImposed = sys.totalHeatRate;
    res.totalHeatRate = std::max(res.heatRateIn, res.heatRateOut);

    {
        const double supplied = res.heatRateIn + res.heatRateImposed;
        const double removed  = res.heatRateOut;
        const double scale = std::max(std::fabs(supplied), std::fabs(removed));
        if (scale > 0.0 && std::fabs(supplied - removed) / scale > 0.02) {
            char b[288];
            std::snprintf(b, sizeof(b),
                          "нарушен тепловой баланс: подведено %.6g Вт, отведено %.6g Вт (расхождение %.1f%%)",
                          supplied, removed, std::fabs(supplied - removed) / scale * 100.0);
            res.warnings.push_back(b);
        }
    }

    res.valid = (res.status == StudySolveStatus::Converged);
    return res.valid;
}

bool femSolveModal(const FemMesh& mesh, const StudyProject& pr,
                   StudyResults& res, std::string& err,
                   std::atomic<bool>* cancelFlag,
                   double* progressOut) {
    res.clear();
    res.analysis = StudyAnalysis::Modal;
    err.clear();
    if (!mesh.built || mesh.elemCount <= 0) {
        err = "нет объёмной сетки — постройте её";
        res.status = StudySolveStatus::Error;
        res.errorMessage = err;
        return false;
    }

    const StudyMaterial& mat = pr.material();
    if (!(mat.density > 0.0)) {
        err = "плотность материала должна быть больше нуля для модального анализа";
        res.status = StudySolveStatus::Error;
        res.errorMessage = err;
        return false;
    }

    FemOperator op;
    FemSystemSetup sys;
    res.status = StudySolveStatus::Preparing;
    if (!femSetupSystem(mesh, pr, false, op, sys, err)) {
        res.status = StudySolveStatus::Error; res.errorMessage = err; return false;
    }

    const int ndof = op.ndof;
    long long nFixed = 0, nFree = 0;
    for (int i = 0; i < ndof; ++i) {
        if (sys.fixed[i]) nFixed++;
        else nFree++;
    }
    if (nFixed == 0 || nFree == 0) {
        err = (nFixed == 0)
            ? "тело не закреплено: для модального анализа нужно закрепление"
            : "все узлы закреплены: свободных степеней свободы нет";
        res.status = StudySolveStatus::Error; res.errorMessage = err; return false;
    }

    std::vector<double> massDiag((size_t)ndof, 0.0);
    {
        const double mNode = mat.density * op.em.volume / 8.0;
        int nodes[8];
        for (int e = 0; e < mesh.elemCount; ++e) {
            mesh.elemNodesByIdx(e, nodes);
            for (int a = 0; a < 8; ++a) {
                const int nd = nodes[a];
                if (nd < 0) continue;
                for (int c = 0; c < 3; ++c) {
                    const int d = nd * 3 + c;
                    if (!sys.fixed[(size_t)d]) massDiag[(size_t)d] += mNode;
                }
            }
        }
    }

    int kReq = pr.solver.modalModes;
    if (kReq < 1) kReq = 1;
    if (kReq > 10) kReq = 10;
    if (kReq > (int)nFree) kReq = (int)nFree;
    const int kSub = std::min((int)nFree, std::min(12, kReq + 2));

    auto mDot = [&](const std::vector<double>& a, const std::vector<double>& b) -> double {
        double s = 0.0;
        for (int i = 0; i < ndof; ++i) {
            if (!sys.fixed[(size_t)i]) s += a[(size_t)i] * massDiag[(size_t)i] * b[(size_t)i];
        }
        return s;
    };

    std::vector<std::vector<double>> V((size_t)kSub, std::vector<double>((size_t)ndof, 0.0));
    for (int j = 0; j < kSub; ++j) {
        for (int nd = 0; nd < mesh.nodeCount; ++nd) {
            const double rx = (mesh.nodeX(nd) - mesh.ox) / std::max(1e-9, mesh.ex * mesh.hx);
            const double ry = (mesh.nodeY(nd) - mesh.oy) / std::max(1e-9, mesh.ey * mesh.hy);
            const double rz = (mesh.nodeZ(nd) - mesh.oz) / std::max(1e-9, mesh.ez * mesh.hz);
            const double w[3] = {
                std::sin(3.14159265358979 * ((j + 1) * 0.5 * rx + 0.17 * ry + 0.11 * j)),
                std::cos(3.14159265358979 * ((j + 1) * 0.4 * ry + 0.23 * rz + 0.19 * j)),
                std::sin(3.14159265358979 * ((j + 1) * 0.6 * rz + 0.29 * rx + 0.31 * j))
            };
            for (int c = 0; c < 3; ++c) {
                const int d = nd * 3 + c;
                if (!sys.fixed[(size_t)d]) V[(size_t)j][(size_t)d] = w[c] + 0.01 * ((d + j) % 7 - 3);
            }
        }
        for (int p = 0; p < j; ++p) {
            const double proj = mDot(V[(size_t)j], V[(size_t)p]);
            for (int i = 0; i < ndof; ++i) V[(size_t)j][(size_t)i] -= proj * V[(size_t)p][(size_t)i];
        }
        const double nm = std::sqrt(std::max(0.0, mDot(V[(size_t)j], V[(size_t)j])));
        if (nm > 0.0) {
            const double inv = 1.0 / nm;
            for (int i = 0; i < ndof; ++i) V[(size_t)j][(size_t)i] *= inv;
        }
    }

    res.status = StudySolveStatus::Running;
    const auto t0 = std::chrono::steady_clock::now();

    const int nSubIter = 8;
    int totalPcgs = 0;
    double lastRel = 1.0;
    std::vector<double> rhs((size_t)ndof, 0.0);
    std::vector<double> Kv((size_t)ndof, 0.0);
    std::vector<double> sol((size_t)ndof, 0.0);
    std::vector<double> tmpHist;
    FemPCGScratch pcgScratch;
    pcgScratch.ensure(ndof);
    StudySolverSettings modalSt = pr.solver;
    if (modalSt.relTolerance > 1e-7) modalSt.relTolerance = 1e-7;

    std::vector<double> lastLambdas((size_t)kReq, 0.0);
    for (int it = 0; it < nSubIter; ++it) {
        if (cancelFlag && cancelFlag->load(std::memory_order_relaxed)) {
            res.status = StudySolveStatus::Error;
            err = "модальный расчёт отменён пользователем";
            res.errorMessage = err;
            return false;
        }
        if (progressOut) *progressOut = (double)it / (double)nSubIter;

        for (int j = 0; j < kSub; ++j) {
            if (cancelFlag && cancelFlag->load(std::memory_order_relaxed)) break;
            for (int i = 0; i < ndof; ++i) {
                rhs[(size_t)i] = sys.fixed[(size_t)i] ? 0.0 : (massDiag[(size_t)i] * V[(size_t)j][(size_t)i]);
                sol[(size_t)i] = V[(size_t)j][(size_t)i];
            }
            bool conv = false;
            double rel = 1.0;
            const int iters = femPCG(op, sys.diag, rhs, sys.fixed, sol, modalSt,
                                     tmpHist, rel, conv, cancelFlag, nullptr, &pcgScratch);
            totalPcgs += iters;
            lastRel = rel;
            V[(size_t)j].swap(sol);
            for (int pass = 0; pass < 2; ++pass) {
                for (int p = 0; p < j; ++p) {
                    const double proj = mDot(V[(size_t)j], V[(size_t)p]);
                    for (int i = 0; i < ndof; ++i)
                        V[(size_t)j][(size_t)i] -= proj * V[(size_t)p][(size_t)i];
                }
            }
            const double nm = std::sqrt(std::max(0.0, mDot(V[(size_t)j], V[(size_t)j])));
            if (nm > 1e-30) {
                const double inv = 1.0 / nm;
                for (int i = 0; i < ndof; ++i) V[(size_t)j][(size_t)i] *= inv;
            }
        }

        std::vector<double> Ksub((size_t)(kSub * kSub), 0.0);
        for (int b = 0; b < kSub; ++b) {
            op.apply(V[(size_t)b], Kv);
            for (int a = 0; a <= b; ++a) {
                double s = 0.0;
                for (int i = 0; i < ndof; ++i) {
                    if (!sys.fixed[(size_t)i]) s += V[(size_t)a][(size_t)i] * Kv[(size_t)i];
                }
                Ksub[(size_t)(a * kSub + b)] = s;
                Ksub[(size_t)(b * kSub + a)] = s;
            }
        }

        std::vector<double> Q((size_t)(kSub * kSub), 0.0);
        for (int i = 0; i < kSub; ++i) Q[(size_t)(i * kSub + i)] = 1.0;
        for (int sweep = 0; sweep < 40; ++sweep) {
            double off = 0.0;
            for (int p = 0; p < kSub; ++p) {
                for (int q = p + 1; q < kSub; ++q) {
                    const double apq = Ksub[(size_t)(p * kSub + q)];
                    off += std::fabs(apq);
                    if (std::fabs(apq) <= 1e-18 * (std::fabs(Ksub[(size_t)(p * kSub + p)]) +
                                                   std::fabs(Ksub[(size_t)(q * kSub + q)]) + 1e-30))
                        continue;
                    const double app = Ksub[(size_t)(p * kSub + p)];
                    const double aqq = Ksub[(size_t)(q * kSub + q)];
                    const double tau = (aqq - app) / (2.0 * apq);
                    const double t = (tau >= 0.0)
                        ? (1.0 / (tau + std::sqrt(1.0 + tau * tau)))
                        : (-1.0 / (-tau + std::sqrt(1.0 + tau * tau)));
                    const double c = 1.0 / std::sqrt(1.0 + t * t);
                    const double s = t * c;
                    Ksub[(size_t)(p * kSub + p)] = app - t * apq;
                    Ksub[(size_t)(q * kSub + q)] = aqq + t * apq;
                    Ksub[(size_t)(p * kSub + q)] = 0.0;
                    Ksub[(size_t)(q * kSub + p)] = 0.0;
                    for (int r = 0; r < kSub; ++r) {
                        if (r != p && r != q) {
                            const double arp = Ksub[(size_t)(r * kSub + p)];
                            const double arq = Ksub[(size_t)(r * kSub + q)];
                            Ksub[(size_t)(r * kSub + p)] = Ksub[(size_t)(p * kSub + r)] = c * arp - s * arq;
                            Ksub[(size_t)(r * kSub + q)] = Ksub[(size_t)(q * kSub + r)] = s * arp + c * arq;
                        }
                        const double qrp = Q[(size_t)(r * kSub + p)];
                        const double qrq = Q[(size_t)(r * kSub + q)];
                        Q[(size_t)(r * kSub + p)] = c * qrp - s * qrq;
                        Q[(size_t)(r * kSub + q)] = s * qrp + c * qrq;
                    }
                }
            }
            if (off <= 1e-14) break;
        }

        std::vector<int> order((size_t)kSub);
        for (int i = 0; i < kSub; ++i) order[(size_t)i] = i;
        std::sort(order.begin(), order.end(), [&](int a, int b) {
            return Ksub[(size_t)(a * kSub + a)] < Ksub[(size_t)(b * kSub + b)];
        });
        std::vector<std::vector<double>> Vnext((size_t)kSub, std::vector<double>((size_t)ndof, 0.0));
        double maxRelChange = 0.0;
        for (int m = 0; m < kSub; ++m) {
            const int col = order[(size_t)m];
            for (int r = 0; r < kSub; ++r) {
                const double w = Q[(size_t)(r * kSub + col)];
                for (int i = 0; i < ndof; ++i) Vnext[(size_t)m][(size_t)i] += w * V[(size_t)r][(size_t)i];
            }
            if (m < kReq) {
                const double lam = std::max(0.0, Ksub[(size_t)(col * kSub + col)]);
                if (it > 0 && lastLambdas[(size_t)m] > 0.0) {
                    const double rc = std::fabs(lam - lastLambdas[(size_t)m]) / lastLambdas[(size_t)m];
                    if (rc > maxRelChange) maxRelChange = rc;
                }
                lastLambdas[(size_t)m] = lam;
            }
        }
        V = std::move(Vnext);
        res.residualHistory.push_back(it == 0 ? 1.0 : maxRelChange);
        if (it >= 2 && maxRelChange < 1e-5) break;
    }

    if (cancelFlag && cancelFlag->load(std::memory_order_relaxed)) {
        res.status = StudySolveStatus::Error;
        err = "модальный расчёт отменён пользователем";
        res.errorMessage = err;
        return false;
    }

    const auto t1 = std::chrono::steady_clock::now();
    res.nodes = mesh.nodeCount;
    res.elements = mesh.elemCount;
    res.dofs = ndof;
    res.iterations = totalPcgs;
    res.finalResidual = res.residualHistory.empty() ? lastRel : res.residualHistory.back();
    res.initialResidual = res.residualHistory.empty() ? 1.0 : res.residualHistory.front();
    res.solveTimeMs = std::chrono::duration<double, std::milli>(t1 - t0).count();
    res.volumeM3 = mesh.volume;
    res.massKg = mesh.massKg;
    res.warnings.insert(res.warnings.end(), sys.warnings.begin(), sys.warnings.end());

    const double twoPi = 6.28318530717958647692;
    res.modalFrequenciesHz.resize((size_t)kReq);
    res.modalModeUx.resize((size_t)kReq);
    res.modalModeUy.resize((size_t)kReq);
    res.modalModeUz.resize((size_t)kReq);
    for (int m = 0; m < kReq; ++m) {
        const double lam = std::max(0.0, lastLambdas[(size_t)m]);
        res.modalFrequenciesHz[(size_t)m] = std::sqrt(lam) / twoPi;
        res.modalModeUx[(size_t)m].resize((size_t)mesh.nodeCount);
        res.modalModeUy[(size_t)m].resize((size_t)mesh.nodeCount);
        res.modalModeUz[(size_t)m].resize((size_t)mesh.nodeCount);
        double maxAmp = 0.0;
        for (int nd = 0; nd < mesh.nodeCount; ++nd) {
            const double x = V[(size_t)m][(size_t)nd * 3 + 0];
            const double y = V[(size_t)m][(size_t)nd * 3 + 1];
            const double z = V[(size_t)m][(size_t)nd * 3 + 2];
            const double amp = std::sqrt(x * x + y * y + z * z);
            if (amp > maxAmp) maxAmp = amp;
        }
        const double norm = (maxAmp > 1e-30) ? (1.0 / maxAmp) : 1.0;
        for (int nd = 0; nd < mesh.nodeCount; ++nd) {
            res.modalModeUx[(size_t)m][(size_t)nd] = V[(size_t)m][(size_t)nd * 3 + 0] * norm;
            res.modalModeUy[(size_t)m][(size_t)nd] = V[(size_t)m][(size_t)nd * 3 + 1] * norm;
            res.modalModeUz[(size_t)m][(size_t)nd] = V[(size_t)m][(size_t)nd * 3 + 2] * norm;
        }
    }
    res.activeModalMode = 0;
    if (kReq > 0) {
        res.ux = res.modalModeUx[0];
        res.uy = res.modalModeUy[0];
        res.uz = res.modalModeUz[0];
        res.maxDisplacement = 1.0;
    }
    res.status = StudySolveStatus::Converged;
    res.valid = true;
    return true;
}
