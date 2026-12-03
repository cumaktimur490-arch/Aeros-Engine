#ifndef AEROS_FEM_SOLVER_H
#define AEROS_FEM_SOLVER_H
// =====================================================
// Aeros CAE — решатели: линейная статика, стационарная теплопередача и модальный анализ
//
// Метод конечных элементов на структурированной гексаэдральной сетке (Q1) из
// fem_mesh.h. Всё в СИ.
//
// Реализация разделена на объявления (fem_solver.h) и два модуля (Фаза 2):
//   - fem/fem_assembly.cpp — сборка матриц элемента, системных нагрузок/ГУ,
//                            оператор K*u по цветовым группам, напряжения и реакции;
//   - fem/fem_solver.cpp   — предусловленный PCG и решатели (статика, тепло, модальный).
// =====================================================

#include "study.h"
#include "fem_mesh.h"

#include <vector>
#include <string>
#include <cmath>
#include <atomic>

// -----------------------------------------------------
// Элементные матрицы. 24 DOF на элемент для упругости (3 компоненты на узел),
// 8 DOF для теплопроводности (скаляр на узел).
// -----------------------------------------------------
struct FemElemMat {
    double Ke[24*24];
    double Kt[8*8];
    double diagE[24];
    double diagT[8];
    double volume;
    bool   elasticReady = false;
    bool   thermalReady = false;
};

// Локальные координаты узлов Q1 в единичном кубе [-1,1]^3 — порядок совпадает с
// FemMesh::elemNodes().
inline void femLocalCoords(int a, double& xi, double& et, double& ze) {
    static const double t[8][3] = {
        {-1,-1,-1}, { 1,-1,-1}, { 1, 1,-1}, {-1, 1,-1},
        {-1,-1, 1}, { 1,-1, 1}, { 1, 1, 1}, {-1, 1, 1}
    };
    xi = t[a][0]; et = t[a][1]; ze = t[a][2];
}

// Производные функций форм в точке Гаусса (в локальных координатах).
inline void femShapeGrad(int a, double xi, double et, double ze,
                         double& dN_dxi, double& dN_det, double& dN_dze) {
    double xa, ea, za;
    femLocalCoords(a, xa, ea, za);
    dN_dxi = 0.125 * xa * (1.0 + ea * et) * (1.0 + za * ze);
    dN_det = 0.125 * (1.0 + xa * xi) * ea * (1.0 + za * ze);
    dN_dze = 0.125 * (1.0 + xa * xi) * (1.0 + ea * et) * za;
}

inline double femSafeRelTolerance(const StudySolverSettings& st, bool& wasFixed) {
    const double t = st.relTolerance;
    wasFixed = !(std::isfinite(t) && t > 0.0 && t < 1.0);
    return wasFixed ? 1e-10 : t;
}

inline double femVonMises(double sxx, double syy, double szz,
                          double sxy, double sxz, double syz) {
    const double d1 = sxx - syy, d2 = syy - szz, d3 = szz - sxx;
    const double v = 0.5*(d1*d1 + d2*d2 + d3*d3) + 3.0*(sxy*sxy + sxz*sxz + syz*syz);
    return (v > 0.0) ? std::sqrt(v) : 0.0;
}

// Матрица упругости D (форма Вольтга, инженерные касательные).
void femElasticD(double E, double nu, double D[6][6]);

// Сборка элементных матриц для ячейки hx*hy*hz. Возвращает false, если материал
// некорректен (E <= 0, nu вне (-1; 0.5), k <= 0).
bool femBuildElemMatrices(FemElemMat& em, double hx, double hy, double hz,
                          double E, double nu, double kCond,
                          bool needElastic, bool needThermal);

// -----------------------------------------------------
// Система: оператор K*u без хранения матрицы + граничные Robin-члены
// -----------------------------------------------------
struct FemOperator {
    const FemMesh* mesh = nullptr;
    FemElemMat     em;
    bool           thermal = false;
    int            ndof = 0;
    std::vector<int> groupStart;   // 9 значений: границы 8 групп в orderElem
    std::vector<int> orderElem;    // плотные индексы элементов, отсортированные по группам
    std::vector<double> robinNode; // конвекция: сумма h*A по граням узла (0 — узла нет)
    std::vector<double> robinFlow; // конвекция: сумма h*A*T_окр по граням узла (Вт)

    void prepare(const FemMesh& m, bool isThermal);
    // Ku = K * u  (u уже содержит предписанные значения на закреплённых DOF)
    void apply(const std::vector<double>& u, std::vector<double>& Ku) const;
};

struct FemPCGScratch {
    std::vector<double> r, z, p, Kp, invDiag;
    inline void ensure(int n) {
        if ((int)r.size() < n) {
            r.resize((size_t)n);
            z.resize((size_t)n);
            p.resize((size_t)n);
            Kp.resize((size_t)n);
            invDiag.resize((size_t)n);
        }
    }
};

struct FemSystemSetup {
    std::vector<double> f;
    std::vector<double> diag;
    std::vector<char>   fixed;
    std::vector<double> prescribed;
    double appliedLoadSum = 0;
    double totalHeatRate  = 0;   // заданный подвод тепла: тепловыделение + поток (Вт)
    std::vector<std::string> warnings;
};

int femPCG(const FemOperator& op,
           const std::vector<double>& diag,
           const std::vector<double>& f,
           const std::vector<char>& fixed,
           std::vector<double>& u,
           const StudySolverSettings& st,
           std::vector<double>& history,
           double& finalRel,
           bool& converged,
           std::atomic<bool>* cancelFlag = nullptr,
           double* progressOut = nullptr,
           FemPCGScratch* extScratch = nullptr);

bool femSetupSystem(const FemMesh& mesh, const StudyProject& pr, bool thermal,
                    FemOperator& op, FemSystemSetup& sys, std::string& err);

void femElemStress(const FemMesh& mesh, double E, double nu,
                   const std::vector<double>& u, int denseElem, double sigma[6]);

void femNodalStresses(const FemMesh& mesh, double E, double nu,
                      const std::vector<double>& u, StudyResults& res);

void femReactions(const FemOperator& op, const std::vector<double>& u,
                  const std::vector<double>& f, const std::vector<char>& fixed,
                  StudyResults& res);

void femHeatReactions(const FemOperator& op, const std::vector<double>& T,
                      const std::vector<double>& f, const std::vector<char>& fixed,
                      StudyResults& res);

double femStrainEnergy(const FemOperator& op, const std::vector<double>& u);

void femNodalHeatFlux(const FemMesh& mesh, double kCond,
                      const std::vector<double>& T, StudyResults& res);

bool femSolveLinearStatic(const FemMesh& mesh, const StudyProject& pr,
                          StudyResults& res, std::string& err,
                          std::atomic<bool>* cancelFlag = nullptr,
                          double* progressOut = nullptr);

bool femSolveSteadyThermal(const FemMesh& mesh, const StudyProject& pr,
                           StudyResults& res, std::string& err,
                           std::atomic<bool>* cancelFlag = nullptr,
                           double* progressOut = nullptr);

bool femSolveModal(const FemMesh& mesh, const StudyProject& pr,
                   StudyResults& res, std::string& err,
                   std::atomic<bool>* cancelFlag = nullptr,
                   double* progressOut = nullptr);

#endif // AEROS_FEM_SOLVER_H
