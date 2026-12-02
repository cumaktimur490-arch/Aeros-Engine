#include "lbm.h"
#include "thermal_lbm.h"   // v1.37.0 — теплоперенос и плавучесть
#include "version.h"   // v1.36.0 — в журнал пишется фактическая версия сборки, а не v1.11.0
#include "globals.h"
#include "debug_log.h"   // v1.25.0 — журнал физики
#include "flow_field.h"
#include "voxel_grid.h"
#include "forces.h"
#include "atmosphere.h"
#include "mem_budget.h"
#include "cuda_api.h"

#include <glm/glm.hpp>
#include <iostream>
#include <cmath>
#include <algorithm>
#include <chrono>
#include <cstring>
#include <limits>
#include <thread>
#include <mutex>
#include <condition_variable>
#include <atomic>

#ifdef _OPENMP
#include <omp.h>
#endif

// v1.32.0 — определение lbmParams перенесено в globals.cpp: все настройки,
// которые попадают в реестр (settings_store.h), живут в одном месте, и реестр
// линкуется без решателя LBM.
bool lbmInitialized = false;
bool lbmConverged = false;
bool lbmCdConverged = false;
float lbmCdLastDelta = 1.0f;
static float s_autoStopPrevCd = 0.0f;
static bool  s_autoStopHasPrev = false;
static int   s_autoStopStableTicks = 0;
static bool  s_gpuLbmActive = false;
int lbmCurrentStep = 0;
float lbmAvgRho = 1.0f;
float lbmAvgKineticEnergy = 0.0f;
float lbmMaxVelocityLB = 0.0f;
float lbmMaxVelocityWorld = 0.0f;
float lbmReynolds = 0.0f;
float lbmReynoldsLB = 0.0f;
float lbmBlockageRatio = 0.0f;
float lbmConvergence = 0.0f;
// v1.27.0 — диагностика устойчивости решателя: сколько популяций за шаг ушло в
// отрицательные значения и сколько было заменено как нефизические. Нули — норма.
long long lbmNegativePops = 0;
long long lbmBadPops = 0;
// Явная диагностика вместо тихой подмены данных (v1.30.0):
long long lbmRhoOutOfRange = 0;   // плотностей вне [0.5; 1.5] — расходимость
long long lbmRhoNonFinite  = 0;   // плотностей NaN/Inf
long long lbmULimited      = 0;   // ячеек, где сработал ограничитель |u| < 0.3
long long lbmPressureNonFinite = 0; // неконечных значений давления за шаг
float lbmTimeMs = 0.0f;
float lbmTKE = 0.0f;

int lbmNx = 0, lbmNy = 0, lbmNz = 0;
float lbmMinX = 0, lbmMinY = 0, lbmMinZ = 0;
float lbmMaxX = 0, lbmMaxY = 0, lbmMaxZ = 0;
float lbmCellSizeX = 0.1f, lbmCellSizeY = 0.1f, lbmCellSizeZ = 0.1f;

// v1.34.0 — бокс самой модели на момент инициализации. Нужен, чтобы понять,
// что воксельная сетка изменилась: раньше сравнивались lbmNx и g_voxNx, но
// теперь домен намеренно больше объекта, и такая проверка перезапускала бы
// решатель каждый кадр.
static float sBodyMin[3] = {0,0,0}, sBodyMax[3] = {-1,-1,-1};
static int   sBodyN[3] = {0,0,0};
static bool  sHasBody = false;

// Снапшот параметров потока и земли на момент initLBM() для живой реакции updateLBM()
static float sInitFlowSpeed = -1.0f;
static float sInitAz = 9999.0f;
static float sInitEl = 9999.0f;
static int   sInitFlowAxis = -1;
static int   sInitFlowSign = 0;
static bool  sInitGroundEn = false;
static float sInitGroundH = 0.0f;
static bool  sInitUseGround = false;
static float sInitGroundHeight = 0.0f;
static float sInitAirDensity = -1.0f;

// Асинхронный рабочий поток LBM (изолированные буферы, передача через O(1) swap)
struct LBMFieldState {
    bool valid = false;
    std::vector<float> rho, ux, uy, uz;
    std::vector<float> uxW, uyW, uzW;
    std::vector<float> pressure, vort, qCrit, tkeField, strain;
    std::vector<float> prevRho;
    int prevTotal = -1;
    int prevStep = -1;
    float prevKinetic = 0.0f;
    float prevMaxVelLB = 0.0f;
    float massIntegral = 0.0f;
    int step = 0;
    float avgRho = 1.0f, avgKE = 0.0f, maxVelLB = 0.0f, maxVelWorld = 0.0f;
    float tke = 0.0f, convergence = 0.0f;
    bool converged = false;
    float pMin = 0.0f, pMax = 0.0f, resRho = 0.0f, resU = 0.0f, timeMs = 0.0f;
    float maxNuTRatio = 0.0f, lastEnstrophy = 0.0f, lastResidualU = 0.0f;
    long long negPops = 0, badPops = 0, rhoOut = 0, rhoNan = 0, uLim = 0, pNan = 0;
    bool cvValid = false;
    glm::vec3 cvForceN{0.0f};
    bool memValid = false;
    glm::vec3 memForceLB{0.0f};
    glm::vec3 memMomentLB{0.0f};
};

static LBMFieldState s_workerState;
static LBMFieldState s_readySnap;
static LBMFieldState s_recycleSnap;
static std::mutex s_snapMtx;
static std::mutex s_asyncMtx;
static std::condition_variable s_asyncCV;
static std::thread s_asyncThread;
static std::atomic<bool> s_asyncStop{false};
static std::atomic<bool> s_asyncRunning{false};
static int s_asyncPendingSteps = 0;
static bool s_cachedCVValid = false;
static glm::vec3 s_cachedCVForceN{0.0f};
static bool s_memValid = false;
static glm::vec3 s_memForceLB{0.0f};
static glm::vec3 s_memMomentLB{0.0f};

// Двусторонняя связь 6-DoF <-> LBM: состояние подвижного тела
static bool s_movingBodyActive = false;
static glm::mat4 s_movingBodyToWorld{1.0f};
static glm::mat4 s_movingWorldToBody{1.0f};
static glm::vec3 s_movingComWorld{0.0f};
static glm::vec3 s_movingComCell{0.0f};
static glm::vec3 s_movingLinVelWorld{0.0f};
static glm::vec3 s_movingAngVelWorld{0.0f};
static glm::vec3 s_movingLinVelLB{0.0f};
static glm::vec3 s_movingAngVelLB{0.0f};
static std::vector<char> s_prevSolidTmp;

static void stepLBMCPUImpl(int steps, bool updateWorldFields, LBMFieldState* st);
static void computeLBMVorticityAndQImpl(LBMFieldState* st);
static bool computeControlVolumeForceWorldFrom(
    const std::vector<float>& rhoVec,
    const std::vector<float>& uxVec,
    const std::vector<float>& uyVec,
    const std::vector<float>& uzVec,
    int step, float avgRho, glm::vec3* outForceN);
// v1.36.0 — число ЯЧЕЕК ЖИДКОСТИ (домен минус твёрдые и земля).
// Раньше средняя плотность считалась как усреднение только по жидкости, но
// делилась на все ячейки домена. Любая модель с заметной долей твёрдых ячеек
// давала lbmAvgRho < 1 (например, сфера D=20 в 92x84x84 — около 0.995, а
// сжатый тестовый канал 0.94), и проверка «разошёлся ли решатель» принимала
// это за потерю массы и ПЕРЕЗАПУСКАЛА расчёт с равновесным полем. Отсюда были
// и «Divergence detected» на ровном месте, и болтанка скорости вместо
// установившегося решения.
static int   sFluidCells = 1;
static float s_syncMassIntegral = 0.0f;
// v1.37.1 — расстояние (манхэттенское, по 6 соседям) до ближайшей твёрдой
// ячейки, в ячейках, с насыщением на 255. Считается ОДИН раз при
// инициализации, потому что это свойство геометрии, а не поля течения.
// Раньше решатель искал стенку перебором 5x5x5 = 125 ячеек на КАЖДУЮ ячейку
// на КАЖДОМ шаге — только ради множителя Ван Дристе; на сетке 1.4 млн ячеек
// это 175 млн итераций за шаг.
static std::vector<unsigned char> lbmWallDist;
static std::vector<float> s_nuT;          // v1.39.0 — подсеточная вязкость (Smagorinsky/WALE) из градиентного прохода
static std::vector<float> s_lbmSDF;       // v1.39.0 — SDF в ячейках LBM (для криволинейных границ BFL)
static float s_maxNuTRatio = 0.0f;
static float s_lastEnstrophy = 0.0f;
static float s_lastResidualU = 0.0f;
static bool  s_didWarmup = false;

// v1.39.0 — 3D тайловая классификация для кэш-блокированной обработки без ветвлений
static constexpr int TILE_X = 32;
static constexpr int TILE_Y = 8;
static constexpr int TILE_Z = 8;
enum TileKind : unsigned char {
    TILE_ALL_SOLID = 0,
    TILE_FLUID_INTERIOR = 1,
    TILE_MIXED = 2
};
struct LBMTile {
    int x0, x1, y0, y1, z0, z1;
    TileKind kind;
};
struct TileMemAccum {
    double fx = 0.0, fy = 0.0, fz = 0.0;
    double mx = 0.0, my = 0.0, mz = 0.0;
};
static std::vector<LBMTile> s_tiles;
static std::vector<TileMemAccum> s_tileMem;
static int s_tileGrid[3] = {0, 0, 0};
static int s_tileSpongeCfg = -1;
static bool s_tileFlagshipCfg = false;
static bool s_tileConvOutletCfg = false;
static bool s_tilePeriodicXCfg = false;
static bool s_tilePeriodicZCfg = false;
static int s_tileAxisCfg = -1;
static int s_tileSignCfg = 0;

std::vector<float> lbmRho;
std::vector<float> lbmUx, lbmUy, lbmUz;
std::vector<float> lbmUxWorld, lbmUyWorld, lbmUzWorld;
std::vector<float> lbmVorticityMag;
std::vector<float> lbmQCriterion;
std::vector<float> lbmPressure;
std::vector<float> lbmTKEField;
std::vector<float> lbmStrainMag;
std::vector<char>  lbmIsSolid;
std::vector<char>  lbmIsGround;

static std::vector<float> f;
static std::vector<float> fNext;

static const int Q = 19;
static const int c[19][3] = {
    {0,0,0},
    {1,0,0}, {-1,0,0}, {0,1,0}, {0,-1,0}, {0,0,1}, {0,0,-1},
    {1,1,0}, {-1,-1,0}, {1,-1,0}, {-1,1,0},
    {1,0,1}, {-1,0,-1}, {1,0,-1}, {-1,0,1},
    {0,1,1}, {0,-1,-1}, {0,1,-1}, {0,-1,1}
};
static const float w[19] = {
    1.0f/3.0f,
    1.0f/18.0f, 1.0f/18.0f, 1.0f/18.0f, 1.0f/18.0f, 1.0f/18.0f, 1.0f/18.0f,
    1.0f/36.0f, 1.0f/36.0f, 1.0f/36.0f, 1.0f/36.0f,
    1.0f/36.0f, 1.0f/36.0f, 1.0f/36.0f, 1.0f/36.0f,
    1.0f/36.0f, 1.0f/36.0f, 1.0f/36.0f, 1.0f/36.0f
};
static const int opp[19] = {
    0, 2,1,4,3,6,5, 8,7,10,9, 12,11,14,13, 16,15,18,17
};
// v1.37.1 — таблица множителя Ван Дристе (1 - exp(-d/2)) для d = 0..6.
// Считается один раз: expf в горячем цикле стоил дороже самого столкновения.
static const float kVanDriest[7] = {
    0.0f,                       // d = 0 — внутри/на стенке (не используется)
    0.3934693403f,              // 1 - exp(-0.5)
    0.6321205588f,              // 1 - exp(-1)
    0.7768698399f,              // 1 - exp(-1.5)
    0.8646647168f,              // 1 - exp(-2)
    0.9179150014f,              // 1 - exp(-2.5)
    0.9502129316f               // 1 - exp(-3)
};
static const float cs2 = 1.0f/3.0f;
static const float invCs2 = 3.0f;
static const float invCs2SqHalf = 4.5f;

inline int idx3D(int x, int y, int z) { return (z*lbmNy + y)*lbmNx + x; }
// v1.40.0 — Настоящая SoA-раскладка: сначала направление, потом ячейка.
inline size_t fIdx(int cell, int q, int total) { return (size_t)q * (size_t)total + (size_t)cell; }

// =====================================================
// v1.11.0 Physics Fix — корректное равновесие без костылей
// =====================================================
// v1.37.1 — «горячее» ядро равновесия без проверок.
//
//computeEquilibriumFast делает пять проверок на вызов (isfinite(rho),
// |u| > 0.3, isfinite(cu), isfinite(feq)) плюс sqrtf. Она вызывается 19 раз
// на ячейку в столкновении, то есть 26 млн раз за шаг на сетке 1.4 млн
// ячеек — и каждый раз проверяет то, что вызывающий УЖЕ обеспечил: rho
// конечна (иначе заменена выше), |u| <= 0.3 (ограничитель стоит до вызова).
// Здесь эти условия — предусловия, а не проверки; при них cu и feq конечны
// автоматически. Физика не меняется: это та же формула, без повторных тестов.
inline float equilibriumKernel(int qi, float rho, float ux, float uy, float uz, float usqr) {
    const float cu = (float)c[qi][0]*ux + (float)c[qi][1]*uy + (float)c[qi][2]*uz;
    return w[qi]*rho*(1.0f + cu*invCs2 + cu*cu*invCs2SqHalf - usqr*1.5f);
}

inline float computeEquilibriumFast(int qi, float rho, float ux, float uy, float uz, float usqr) {
    // ИСПРАВЛЕНО: здесь стоял `rho = glm::clamp(rho, 0.8f, 1.2f)` с комментарием
    // «без потери физики». Потеря была: равновесные популяции обязаны давать
    //   sum_i feq_i       = rho        (масса)
    //   sum_i feq_i * c_i = rho * u    (импульс)
    // а с подменой rho сумма feq соответствовала НЕ плотности ячейки, а обрезанной
    // величине. Каждый шаг столкновения после этого добавлял/отнимал массу там,
    // где плотность выходила за [0.8; 1.2], то есть давление p = rho0*cs2*(rho-1)
    // и суммарная масса поля искажались молча. Корректная плотность больше не
    // ограничивается; невалидная (NaN/Inf) по-прежнему заменяется единицей, но
    // теперь это видно по счётчику lbmRhoNonFinite (см. шаг столкновений).
    if (!std::isfinite(rho)) rho = 1.0f;

    // Ограничиваем usqr для стабильности, но сохраняем направление.
    // Это не подмена данных, а требование устойчивости явного LBM: при |u| >= 0.3
    // (Ma_LB ~ 0.52) равновесная функция может стать отрицательной и схема
    // расходится. Факт срабатывания считается в lbmULimited.
    if (usqr > 0.09f) { // |u| < 0.3 в решеточных единицах — предел стабильности
        float scale = sqrtf(0.09f / usqr);
        ux *= scale; uy *= scale; uz *= scale;
        usqr = ux*ux + uy*uy + uz*uz;
    }

    float cu = (float)c[qi][0]*ux + (float)c[qi][1]*uy + (float)c[qi][2]*uz;
    // cu может быть до ~0.3, не климпим жестко, только проверка на NaN
    if (!std::isfinite(cu)) cu = 0.0f;

    float feq = w[qi]*rho*(1.0f + cu*invCs2 + cu*cu*invCs2SqHalf - usqr*1.5f);
    if (!std::isfinite(feq)) feq = w[qi]*rho;
    // v1.27.0 — обнуление отрицательных feq убрано.
    //
    // При ограничении |u| <= 0.3 (оно применяется выше) равновесная функция
    // неотрицательна аналитически: худший случай cu = -0.3, usqr = 0.09 даёт
    // feq/(w*rho) = 1 - 0.9 + 0.405 - 0.135 = 0.37 > 0. То есть прежнее
    // «if (feq < 0) feq = 0» срабатывало только на испорченных данных и при этом
    // нарушало сохранение массы и импульса (сумма feq переставала равняться rho),
    // из-за чего плотность дрейфовала, а решатель уходил в перезапуск.
    return feq;
}

// =====================================================
// v1.39.0 — ФЛАГМАНСКОЕ ЯДРО LBM D3Q19: MRT (d'Humieres 2002),
// Regularized (Latt-Chopard 2006), WALE (Nicoud-Ducros 1999) и 3D-тайлинг.
// =====================================================
static const float kMRT_M[19][19] = {
    // 0: rho = 1
    { 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1 },
    // 1: e = -30 + 19*|c|^2  (|c|^2=0:-30, 1:-11, 2:+8)
    { -30, -11,-11,-11,-11,-11,-11, 8,8,8,8, 8,8,8,8, 8,8,8,8 },
    // 2: eps = 12 (0), -4 (1), +1 (2)
    { 12, -4,-4,-4,-4,-4,-4, 1,1,1,1, 1,1,1,1, 1,1,1,1 },
    // 3: jx = cx
    { 0, 1,-1, 0,0, 0,0, 1,-1,1,-1, 1,-1,1,-1, 0,0,0,0 },
    // 4: qx = (-4 if |c|^2==1 else 1) * cx
    { 0, -4,4, 0,0, 0,0, 1,-1,1,-1, 1,-1,1,-1, 0,0,0,0 },
    // 5: jy = cy
    { 0, 0,0, 1,-1, 0,0, 1,-1,-1,1, 0,0,0,0, 1,-1,1,-1 },
    // 6: qy = (-4 if |c|^2==1 else 1) * cy
    { 0, 0,0, -4,4, 0,0, 1,-1,-1,1, 0,0,0,0, 1,-1,1,-1 },
    // 7: jz = cz
    { 0, 0,0, 0,0, 1,-1, 0,0,0,0, 1,-1,-1,1, 1,-1,-1,1 },
    // 8: qz = (-4 if |c|^2==1 else 1) * cz
    { 0, 0,0, 0,0, -4,4, 0,0,0,0, 1,-1,-1,1, 1,-1,-1,1 },
    // 9: 3*pxx = 3*cx^2 - |c|^2
    { 0, 2,2, -1,-1, -1,-1, 1,1,1,1, 1,1,1,1, -2,-2,-2,-2 },
    // 10: 3*pi_xx = (-2 if |c|^2==1 else 1) * (3*cx^2 - |c|^2)
    { 0, -4,-4, 2,2, 2,2, 1,1,1,1, 1,1,1,1, -2,-2,-2,-2 },
    // 11: pww = cy^2 - cz^2
    { 0, 0,0, 1,1, -1,-1, 1,1,1,1, -1,-1,-1,-1, 0,0,0,0 },
    // 12: pi_ww = (-2 if |c|^2==1 else 1) * (cy^2 - cz^2)
    { 0, 0,0, -2,-2, 2,2, 1,1,1,1, -1,-1,-1,-1, 0,0,0,0 },
    // 13: pxy = cx*cy
    { 0, 0,0, 0,0, 0,0, 1,1,-1,-1, 0,0,0,0, 0,0,0,0 },
    // 14: pyz = cy*cz
    { 0, 0,0, 0,0, 0,0, 0,0,0,0, 0,0,0,0, 1,1,-1,-1 },
    // 15: pxz = cx*cz
    { 0, 0,0, 0,0, 0,0, 0,0,0,0, 1,1,-1,-1, 0,0,0,0 },
    // 16: mx = (cy^2 - cz^2)*cx
    { 0, 0,0, 0,0, 0,0, 1,-1,1,-1, -1,1,-1,1, 0,0,0,0 },
    // 17: my = (cz^2 - cx^2)*cy
    { 0, 0,0, 0,0, 0,0, -1,1,1,-1, 0,0,0,0, 1,-1,1,-1 },
    // 18: mz = (cx^2 - cy^2)*cz
    { 0, 0,0, 0,0, 0,0, 0,0,0,0, 1,-1,-1,1, -1,1,1,-1 }
};
static const float kMRT_invD[19] = {
    1.0f/19.0f, 1.0f/2394.0f, 1.0f/252.0f,
    1.0f/10.0f, 1.0f/40.0f, 1.0f/10.0f, 1.0f/40.0f, 1.0f/10.0f, 1.0f/40.0f,
    1.0f/36.0f, 1.0f/72.0f, 1.0f/12.0f, 1.0f/24.0f,
    1.0f/4.0f, 1.0f/4.0f, 1.0f/4.0f,
    1.0f/8.0f, 1.0f/8.0f, 1.0f/8.0f
};

bool lbmVerifyMRTOrthogonality() {
    for (int i = 0; i < 19; ++i) {
        for (int j = 0; j < 19; ++j) {
            double dot = 0.0;
            for (int k = 0; k < 19; ++k) dot += (double)kMRT_M[i][k] * (double)kMRT_M[j][k];
            if (i == j) {
                double expected = 1.0 / (double)kMRT_invD[i];
                if (std::fabs(dot - expected) > 1e-3) return false;
            } else {
                if (std::fabs(dot) > 1e-6) return false;
            }
        }
    }
    return true;
}

LBMCollisionMode lbmEffectiveCollisionMode() {
    if (lbmParams.collisionMode == 2) return LBMCollisionMode::MRT;
    if (lbmParams.collisionMode == 3) return LBMCollisionMode::Regularized;
    if (lbmParams.collisionMode == 1 || (lbmParams.collisionMode == 0 && lbmParams.useTRT))
        return LBMCollisionMode::TRT;
    return LBMCollisionMode::BGK;
}

LBMTurbulenceModel lbmEffectiveTurbulenceModel() {
    if (!lbmParams.useTurbulence || lbmParams.turbulenceModel == 0)
        return LBMTurbulenceModel::None;
    if (lbmParams.turbulenceModel == 2) return LBMTurbulenceModel::WALE;
    return LBMTurbulenceModel::Smagorinsky;
}

const char* lbmCollisionModeName(LBMCollisionMode m) {
    switch (m) {
        case LBMCollisionMode::BGK: return "BGK (SRT)";
        case LBMCollisionMode::TRT: return "TRT (Lambda=3/16)";
        case LBMCollisionMode::MRT: return "MRT (d'Humieres D3Q19)";
        case LBMCollisionMode::Regularized: return "Regularized (Hermite PR-LBM)";
    }
    return "BGK";
}

const char* lbmTurbulenceModelName(LBMTurbulenceModel m) {
    switch (m) {
        case LBMTurbulenceModel::None: return "Laminar (SGS off)";
        case LBMTurbulenceModel::Smagorinsky: return "Smagorinsky + Van Driest";
        case LBMTurbulenceModel::WALE: return "WALE (Nicoud-Ducros 1999)";
    }
    return "Smagorinsky";
}

void lbmApplyFlagshipPreset() {
    lbmParams.enabled = true;
    lbmParams.collisionMode = (int)LBMCollisionMode::MRT;
    lbmParams.useTRT = false;
    lbmParams.useTurbulence = true;
    lbmParams.turbulenceModel = (int)LBMTurbulenceModel::WALE;
    lbmParams.waleC = 0.325f;
    lbmParams.useFlagshipBoundaries = true;
    lbmParams.useConvectiveOutlet = true;
    lbmParams.spongeLayers = 8;
    lbmParams.spongeStrength = 0.65f;
    lbmParams.useCurvedBoundary = true;
    lbmParams.useWallModel = true;
    lbmParams.rampSteps = 0;
    lbmParams.autoWarmup = false;
}

float lbmMaxNuTRatio() { return s_maxNuTRatio; }
float lbmMassDrift() { return std::fabs(lbmAvgRho - 1.0f); }
float lbmEnstrophy() { return s_lastEnstrophy; }
long long lbmFluidCellCount() { return (long long)sFluidCells; }
float lbmGetResidualRho() { return lbmResidualRho; }
float lbmGetResidualU() { return s_lastResidualU; }

static inline float trtRelaxationMinus(float invTau) {
    // Magic parameter Lambda = (tau+ - 0.5) * (tau- - 0.5) = 3/16,
    // where tau+ = 1 / omega+ = 1 / invTau (AI_PHYSICS_CONTRACT §2.1).
    const float tauPlus = (invTau > 1e-6f) ? (1.0f / invTau) : 1.0f;
    const float m = tauPlus - 0.5f;
    const float tauMinus = (std::fabs(m) > 1e-6f) ? (0.1875f / m + 0.5f) : 1.0f;
    return 1.0f / std::max(0.05f, tauMinus);
}

static inline void collideCellMRT(float* __restrict cellF, float rho,
                                  float ueX, float ueY, float ueZ, float ueSqr,
                                  float invTau, bool hasForce, float Fx, float Fy, float Fz,
                                  long long& negPops) {
    float fLoc[19];
    for (int qi = 0; qi < 19; ++qi) {
        float fi = cellF[qi];
        fLoc[qi] = std::isfinite(fi) ? fi : equilibriumKernel(qi, rho, ueX, ueY, ueZ, ueSqr);
    }

    // Разреженное аналитическое прямое преобразование kMRT_M * fLoc (эквивалентно
    // полному умножению 19x19, но без нулевых членов — в ~6x быстрее).
    const float s0 = fLoc[0];
    const float a1 = fLoc[1] + fLoc[2],  d1 = fLoc[1] - fLoc[2];
    const float a2 = fLoc[3] + fLoc[4],  d2 = fLoc[3] - fLoc[4];
    const float a3 = fLoc[5] + fLoc[6],  d3 = fLoc[5] - fLoc[6];
    const float b1 = fLoc[7]  + fLoc[8],  g1 = fLoc[7]  - fLoc[8];
    const float b2 = fLoc[9]  + fLoc[10], g2 = fLoc[9]  - fLoc[10];
    const float b3 = fLoc[11] + fLoc[12], g3 = fLoc[11] - fLoc[12];
    const float b4 = fLoc[13] + fLoc[14], g4 = fLoc[13] - fLoc[14];
    const float b5 = fLoc[15] + fLoc[16], g5 = fLoc[15] - fLoc[16];
    const float b6 = fLoc[17] + fLoc[18], g6 = fLoc[17] - fLoc[18];

    const float A = a1 + a2 + a3;
    const float B = b1 + b2 + b3 + b4 + b5 + b6;
    const float gx_d = g1 + g2 + g3 + g4;
    const float gy_d = g1 - g2 + g5 + g6;
    const float gz_d = g3 - g4 + g5 - g6;
    const float Bxy = b1 + b2, Bxz = b3 + b4, Byz = b5 + b6;
    const float PxxA = 2.0f*a1 - a2 - a3;
    const float PxxB = Bxy + Bxz - 2.0f*Byz;
    const float PwwA = a2 - a3;
    const float PwwB = Bxy - Bxz;

    float m[19];
    m[0]  = s0 + A + B;
    m[1]  = -30.0f*s0 - 11.0f*A + 8.0f*B;
    m[2]  =  12.0f*s0 - 4.0f*A + B;
    m[3]  = d1 + gx_d;   m[4]  = -4.0f*d1 + gx_d;
    m[5]  = d2 + gy_d;   m[6]  = -4.0f*d2 + gy_d;
    m[7]  = d3 + gz_d;   m[8]  = -4.0f*d3 + gz_d;
    m[9]  = PxxA + PxxB; m[10] = -2.0f*PxxA + PxxB;
    m[11] = PwwA + PwwB; m[12] = -2.0f*PwwA + PwwB;
    m[13] = b1 - b2;
    m[14] = b5 - b6;
    m[15] = b3 - b4;
    m[16] = (g1 + g2) - (g3 + g4);
    m[17] = -(g1 - g2) + (g5 + g6);
    m[18] = (g3 - g4) - (g5 - g6);

    const float invRho = (rho > 1e-6f) ? (1.0f / rho) : 1.0f;
    const float jx = rho * ueX, jy = rho * ueY, jz = rho * ueZ;
    const float j2 = jx*jx + jy*jy + jz*jz;
    float meq[19];
    meq[0]  = rho;
    meq[1]  = -11.0f * rho + 19.0f * j2 * invRho;
    meq[2]  =   3.0f * rho - 5.5f  * j2 * invRho;
    meq[3]  = jx;
    meq[4]  = -(2.0f/3.0f) * jx;
    meq[5]  = jy;
    meq[6]  = -(2.0f/3.0f) * jy;
    meq[7]  = jz;
    meq[8]  = -(2.0f/3.0f) * jz;
    meq[9]  = (2.0f*jx*jx - jy*jy - jz*jz) * invRho;
    meq[10] = -0.5f * meq[9];
    meq[11] = (jy*jy - jz*jz) * invRho;
    meq[12] = -0.5f * meq[11];
    meq[13] = (jx * jy) * invRho;
    meq[14] = (jy * jz) * invRho;
    meq[15] = (jx * jz) * invRho;
    meq[16] = 0.0f;
    meq[17] = 0.0f;
    meq[18] = 0.0f;

    const float sQ = trtRelaxationMinus(invTau);
    const float s[19] = {
        0.0f, 1.19f, 1.40f,
        0.0f, sQ, 0.0f, sQ, 0.0f, sQ,
        invTau, 1.40f, invTau, 1.40f,
        invTau, invTau, invTau,
        1.40f, 1.40f, 1.40f
    };

    float fm[19];
    if (hasForce) {
        float src[19];
        for (int qi = 0; qi < 19; ++qi) {
            const float cx = (float)c[qi][0], cy = (float)c[qi][1], cz = (float)c[qi][2];
            const float cu = cx*ueX + cy*ueY + cz*ueZ;
            src[qi] = 3.0f * w[qi] * ((cx - ueX + 3.0f*cu*cx) * Fx +
                                      (cy - ueY + 3.0f*cu*cy) * Fy +
                                      (cz - ueZ + 3.0f*cu*cz) * Fz);
        }
        for (int r = 0; r < 19; ++r) {
            float acc = 0.0f;
            for (int qi = 0; qi < 19; ++qi) acc += kMRT_M[r][qi] * src[qi];
            fm[r] = acc;
        }
    }

    float e[19];
    for (int r = 0; r < 19; ++r) {
        float val = m[r] - s[r] * (m[r] - meq[r]);
        if (hasForce) val += (1.0f - 0.5f * s[r]) * fm[r];
        e[r] = kMRT_invD[r] * val;
    }

    // Разреженное аналитическое обратное преобразование M^T * (D^-1 * mPost)
    const float evA = e[0] - 11.0f*e[1] - 4.0f*e[2];
    const float evB = e[0] + 8.0f*e[1] + e[2];
    const float pxx_m = e[9] - 2.0f*e[10];
    const float pww_m = e[11] - 2.0f*e[12];
    const float ex = evA + 2.0f*pxx_m;
    const float ey = evA - pxx_m + pww_m;
    const float ez = evA - pxx_m - pww_m;
    const float ox = e[3] - 4.0f*e[4];
    const float oy = e[5] - 4.0f*e[6];
    const float oz = e[7] - 4.0f*e[8];

    const float pxx_p = e[9] + e[10];
    const float pww_p = e[11] + e[12];
    const float eb_xy = evB + pxx_p + pww_p;
    const float eb_xz = evB + pxx_p - pww_p;
    const float eb_yz = evB - 2.0f*pxx_p;

    const float e78 = eb_xy + e[13],   e910 = eb_xy - e[13];
    const float e1112 = eb_xz + e[15], e1314 = eb_xz - e[15];
    const float e1516 = eb_yz + e[14], e1718 = eb_yz - e[14];

    const float uxp = e[3] + e[4], uyp = e[5] + e[6], uzp = e[7] + e[8];
    const float o78   = uxp + uyp + e[16] - e[17];
    const float o910  = uxp - uyp + e[16] + e[17];
    const float o1112 = uxp + uzp - e[16] + e[18];
    const float o1314 = uxp - uzp - e[16] - e[18];
    const float o1516 = uyp + uzp + e[17] - e[18];
    const float o1718 = uyp - uzp + e[17] + e[18];

    float out[19];
    out[0]  = e[0] - 30.0f*e[1] + 12.0f*e[2];
    out[1]  = ex + ox;    out[2]  = ex - ox;
    out[3]  = ey + oy;    out[4]  = ey - oy;
    out[5]  = ez + oz;    out[6]  = ez - oz;
    out[7]  = e78 + o78;  out[8]  = e78 - o78;
    out[9]  = e910 + o910;out[10] = e910 - o910;
    out[11] = e1112+o1112;out[12] = e1112-o1112;
    out[13] = e1314+o1314;out[14] = e1314-o1314;
    out[15] = e1516+o1516;out[16] = e1516-o1516;
    out[17] = e1718+o1718;out[18] = e1718-o1718;

    for (int qi = 0; qi < 19; ++qi) {
        float val = out[qi];
        if (!std::isfinite(val)) val = equilibriumKernel(qi, rho, ueX, ueY, ueZ, ueSqr);
        if (val < 0.0f) negPops++;
        cellF[qi] = val;
    }
}

static inline void collideCellRegularized(float* __restrict cellF, float rho,
                                          float ueX, float ueY, float ueZ, float ueSqr,
                                          float invTau, bool hasForce, float Fx, float Fy, float Fz,
                                          long long& negPops) {
    float feq[19];
    float Pxx = 0.0f, Pyy = 0.0f, Pzz = 0.0f, Pxy = 0.0f, Pxz = 0.0f, Pyz = 0.0f;
    for (int qi = 0; qi < 19; ++qi) {
        float eq = equilibriumKernel(qi, rho, ueX, ueY, ueZ, ueSqr);
        float fi = cellF[qi];
        if (!std::isfinite(fi)) fi = eq;
        float neq = fi - eq;
        if (hasForce) {
            const float cx = (float)c[qi][0], cy = (float)c[qi][1], cz = (float)c[qi][2];
            const float cu = cx*ueX + cy*ueY + cz*ueZ;
            float src = 3.0f * w[qi] * ((cx - ueX + 3.0f*cu*cx) * Fx +
                                        (cy - ueY + 3.0f*cu*cy) * Fy +
                                        (cz - ueZ + 3.0f*cu*cz) * Fz);
            neq += 0.5f * src;
        }
        feq[qi] = eq;
        const float cx = (float)c[qi][0], cy = (float)c[qi][1], cz = (float)c[qi][2];
        Pxx += cx * cx * neq;
        Pyy += cy * cy * neq;
        Pzz += cz * cz * neq;
        Pxy += cx * cy * neq;
        Pxz += cx * cz * neq;
        Pyz += cy * cz * neq;
    }
    const float oneMinusOmega = 1.0f - invTau;
    const float guoK = 1.0f - 0.5f * invTau;
    for (int qi = 0; qi < 19; ++qi) {
        const float cx = (float)c[qi][0], cy = (float)c[qi][1], cz = (float)c[qi][2];
        const float qPi = (cx*cx - cs2)*Pxx + (cy*cy - cs2)*Pyy + (cz*cz - cs2)*Pzz
                        + 2.0f*(cx*cy*Pxy + cx*cz*Pxz + cy*cz*Pyz);
        const float f1 = 4.5f * w[qi] * qPi;
        float fNew = feq[qi] + oneMinusOmega * f1;
        if (hasForce) {
            const float cu = cx*ueX + cy*ueY + cz*ueZ;
            const float src = 3.0f * w[qi] * ((cx - ueX + 3.0f*cu*cx) * Fx +
                                              (cy - ueY + 3.0f*cu*cy) * Fy +
                                              (cz - ueZ + 3.0f*cu*cz) * Fz);
            fNew += guoK * src;
        }
        if (!std::isfinite(fNew)) fNew = feq[qi];
        if (fNew < 0.0f) negPops++;
        cellF[qi] = fNew;
    }
}

static inline void collideCellBGKOrTRT(float* __restrict cellF, float rho,
                                        float ueX, float ueY, float ueZ, float ueSqr,
                                        float invTau, bool trt, float sMinus,
                                        bool hasForce, float Fx, float Fy, float Fz,
                                        long long& negPops) {
    for (int qi = 0; qi < 19; ++qi) {
        const int qo = opp[qi];
        if (qo < qi) continue;
        float feq = equilibriumKernel(qi, rho, ueX, ueY, ueZ, ueSqr);
        float fi = cellF[qi];
        if (!std::isfinite(fi)) fi = feq;
        float srcI = 0.0f;
        if (hasForce) {
            const float cx = (float)c[qi][0], cy = (float)c[qi][1], cz = (float)c[qi][2];
            const float cu = cx*ueX + cy*ueY + cz*ueZ;
            srcI = 3.0f * w[qi] * ((cx - ueX + 3.0f*cu*cx) * Fx +
                                   (cy - ueY + 3.0f*cu*cy) * Fy +
                                   (cz - ueZ + 3.0f*cu*cz) * Fz);
        }
        if (qo == qi) {
            float fNew = fi - (fi - feq) * invTau + (1.0f - 0.5f*invTau) * srcI;
            if (!std::isfinite(fNew)) fNew = feq;
            if (fNew < 0.0f) negPops++;
            cellF[qi] = fNew;
            continue;
        }
        float feqO = equilibriumKernel(qo, rho, ueX, ueY, ueZ, ueSqr);
        float fo = cellF[qo];
        if (!std::isfinite(fo)) fo = feqO;
        float srcO = 0.0f;
        if (hasForce) {
            const float cx = (float)c[qo][0], cy = (float)c[qo][1], cz = (float)c[qo][2];
            const float cu = cx*ueX + cy*ueY + cz*ueZ;
            srcO = 3.0f * w[qo] * ((cx - ueX + 3.0f*cu*cx) * Fx +
                                   (cy - ueY + 3.0f*cu*cy) * Fy +
                                   (cz - ueZ + 3.0f*cu*cz) * Fz);
        }
        const float srcP = 0.5f*(srcI + srcO);
        const float srcM = 0.5f*(srcI - srcO);
        const float fp = 0.5f*(fi + fo), fm = 0.5f*(fi - fo);
        const float ep = 0.5f*(feq + feqO), em = 0.5f*(feq - feqO);
        const float fpN = fp - invTau*(fp - ep);
        const float fmN = trt ? (fm - sMinus*(fm - em)) : (fm - invTau*(fm - em));
        float newI = fpN + fmN + (1.0f - 0.5f*invTau)*srcP + (1.0f - 0.5f*sMinus)*srcM;
        float newO = fpN - fmN + (1.0f - 0.5f*invTau)*srcP - (1.0f - 0.5f*sMinus)*srcM;
        if (!std::isfinite(newI)) newI = feq;
        if (!std::isfinite(newO)) newO = feqO;
        if (newI < 0.0f) negPops++;
        if (newO < 0.0f) negPops++;
        cellF[qi] = newI;
        cellF[qo] = newO;
    }
}

static void computeFlowAxis(int& axis, int& sign, glm::vec3& dirNorm);

static void rebuildLBMTiles() {
    s_tiles.clear();
    if (lbmNx <= 0 || lbmNy <= 0 || lbmNz <= 0) return;
    int flowAxis, flowSign;
    glm::vec3 flowDir;
    computeFlowAxis(flowAxis, flowSign, flowDir);
    const int Nx = lbmNx, Ny = lbmNy, Nz = lbmNz;
    const int axisLen = (flowAxis == 0) ? Nx : ((flowAxis == 1) ? Ny : Nz);
    const int spongeN = !lbmParams.periodicX
                      ? (lbmParams.useFlagshipBoundaries
                         ? std::max(0, std::min(lbmParams.spongeLayers, axisLen / 3))
                         : (lbmParams.useConvectiveOutlet ? std::max(0, std::min(4, axisLen / 4)) : 0))
                      : 0;

    s_tileGrid[0] = (Nx + TILE_X - 1) / TILE_X;
    s_tileGrid[1] = (Ny + TILE_Y - 1) / TILE_Y;
    s_tileGrid[2] = (Nz + TILE_Z - 1) / TILE_Z;
    s_tiles.reserve((size_t)s_tileGrid[0] * s_tileGrid[1] * s_tileGrid[2]);

    const char* solidPtr = lbmIsSolid.data();
    const char* groundPtr = lbmIsGround.data();

    for (int tz = 0; tz < Nz; tz += TILE_Z) {
        const int z1 = std::min(Nz, tz + TILE_Z);
        for (int ty = 0; ty < Ny; ty += TILE_Y) {
            const int y1 = std::min(Ny, ty + TILE_Y);
            for (int tx = 0; tx < Nx; tx += TILE_X) {
                const int x1 = std::min(Nx, tx + TILE_X);
                bool anyFluid = false;
                bool anySolidOrHalo = false;
                bool touchesBoundary = (tx == 0 || x1 == Nx || ty == 0 || y1 == Ny || tz == 0 || z1 == Nz);
                if (!touchesBoundary && spongeN > 0) {
                    if (flowAxis == 0) {
                        if (flowSign > 0 && x1 > Nx - 1 - spongeN) touchesBoundary = true;
                        if (flowSign < 0 && tx < 1 + spongeN) touchesBoundary = true;
                    } else if (flowAxis == 1) {
                        if (flowSign > 0 && y1 > Ny - 1 - spongeN) touchesBoundary = true;
                        if (flowSign < 0 && ty < 1 + spongeN) touchesBoundary = true;
                    } else {
                        if (flowSign > 0 && z1 > Nz - 1 - spongeN) touchesBoundary = true;
                        if (flowSign < 0 && tz < 1 + spongeN) touchesBoundary = true;
                    }
                }
                for (int z = tz; z < z1; ++z) {
                    for (int y = ty; y < y1; ++y) {
                        const int row = (z*Ny + y)*Nx;
                        for (int x = tx; x < x1; ++x) {
                            const int c0 = row + x;
                            if (solidPtr[c0] || groundPtr[c0]) anySolidOrHalo = true;
                            else anyFluid = true;
                        }
                    }
                }
                if (anyFluid && !touchesBoundary && !anySolidOrHalo) {
                    // Проверяем 1-слойное гало вокруг тайла: чтобы внутренний
                    // проход и перенос не знали слова "граница"
                    const int hx0 = tx - 1, hx1 = x1;
                    const int hy0 = ty - 1, hy1 = y1;
                    const int hz0 = tz - 1, hz1 = z1;
                    for (int z = hz0; z <= hz1 && !anySolidOrHalo; ++z)
                        for (int y = hy0; y <= hy1 && !anySolidOrHalo; ++y) {
                            const int row = (z*Ny + y)*Nx;
                            for (int x = hx0; x <= hx1; ++x) {
                                if (solidPtr[row + x] || groundPtr[row + x]) {
                                    anySolidOrHalo = true;
                                    break;
                                }
                            }
                        }
                }
                TileKind kind = TILE_MIXED;
                if (!anyFluid) kind = TILE_ALL_SOLID;
                else if (!touchesBoundary && !anySolidOrHalo) kind = TILE_FLUID_INTERIOR;
                s_tiles.push_back(LBMTile{tx, x1, ty, y1, tz, z1, kind});
            }
        }
    }
    s_tileSpongeCfg = lbmParams.spongeLayers;
    s_tileFlagshipCfg = lbmParams.useFlagshipBoundaries;
    s_tileConvOutletCfg = lbmParams.useConvectiveOutlet;
    s_tilePeriodicXCfg = lbmParams.periodicX;
    s_tilePeriodicZCfg = lbmParams.periodicZ;
    s_tileAxisCfg = flowAxis;
    s_tileSignCfg = flowSign;
    s_tileMem.assign(s_tiles.size(), TileMemAccum{});
}

static inline float sanitizeVelScale(float speed, float u0) {
    if (!std::isfinite(u0) || u0 < 1e-6f) u0 = 0.08f;
    if (!std::isfinite(speed) || speed < 0.0f) return 20.0f;
    float s = speed / u0;
    if (!std::isfinite(s) || s > 1.0e6f) return 20.0f;
    if (s < 0.01f) s = 0.01f;
    return s;
}

static void computeInletVelocityLB(float& ux, float& uy, float& uz) {
    float az = glm::radians(flowAzimuth);
    float el = glm::radians(flowElevation);
    float ce = cosf(el), se = sinf(el);
    float ca = cosf(az), sa = sinf(az);
    float dx = ce*ca, dy = se, dz = ce*sa;
    float len = sqrtf(dx*dx + dy*dy + dz*dz);
    if (len < 1e-6f || !std::isfinite(len)) { dx = 1; dy = 0; dz = 0; len = 1; }
    dx /= len; dy /= len; dz /= len;
    float U0 = lbmParams.U0;
    if (!std::isfinite(U0) || U0 < 1e-6f) U0 = 0.08f;
    if (U0 > 0.15f) U0 = 0.15f; // стабильный предел 0.15, не 0.25
    ux = dx * U0; uy = dy * U0; uz = dz * U0;
}

static void computeFlowAxis(int& axis, int& sign, glm::vec3& dirNorm) {
    float az = glm::radians(flowAzimuth);
    float el = glm::radians(flowElevation);
    float ce = cosf(el), se = sinf(el);
    float ca = cosf(az), sa = sinf(az);
    dirNorm = glm::vec3(ce*ca, se, ce*sa);
    float len = glm::length(dirNorm);
    if (len < 1e-6f || !std::isfinite(len)) dirNorm = glm::vec3(1,0,0);
    else dirNorm = dirNorm / len;
    float ax = fabsf(dirNorm.x), ay = fabsf(dirNorm.y), azv = fabsf(dirNorm.z);
    if (ax >= ay && ax >= azv) { axis = 0; sign = (dirNorm.x > 0) ? 1 : -1; }
    else if (ay >= azv) { axis = 1; sign = (dirNorm.y > 0) ? 1 : -1; }
    else { axis = 2; sign = (dirNorm.z > 0) ? 1 : -1; }
}

static CudaLbmConfig makeCudaLbmConfig(float tau0, float inUx, float inUy, float inUz,
                                       int flowAxis, int flowSign,
                                       float velScale, float rhoOut, bool includeSDF) {
    CudaLbmConfig cfg{};
    cfg.nx = lbmNx; cfg.ny = lbmNy; cfg.nz = lbmNz;
    cfg.tau = tau0;
    const LBMTurbulenceModel tm = lbmEffectiveTurbulenceModel();
    cfg.turbulenceModel = (tm == LBMTurbulenceModel::WALE) ? 1 : 0;
    cfg.smagorinskyC = (tm == LBMTurbulenceModel::Smagorinsky)
        ? glm::clamp(std::isfinite(lbmParams.smagorinskyC) ? lbmParams.smagorinskyC : 0.12f, 0.0f, 0.3f) : 0.0f;
    cfg.waleC = (tm == LBMTurbulenceModel::WALE)
        ? glm::clamp(std::isfinite(lbmParams.waleC) ? lbmParams.waleC : 0.325f, 0.0f, 0.6f) : 0.0f;
    cfg.inUx = inUx; cfg.inUy = inUy; cfg.inUz = inUz;
    cfg.flowAxis = flowAxis; cfg.flowSign = flowSign;
    cfg.useConvectiveOutlet = lbmParams.useConvectiveOutlet ? 1 : 0;
    const int axisLen = (flowAxis == 0) ? lbmNx : ((flowAxis == 1) ? lbmNy : lbmNz);
    cfg.spongeLayers = !lbmParams.periodicX
        ? (lbmParams.useFlagshipBoundaries
            ? std::max(0, std::min(lbmParams.spongeLayers, axisLen / 3))
            : (lbmParams.useConvectiveOutlet ? std::max(0, std::min(4, axisLen / 4)) : 0))
        : 0;
    cfg.spongeStrength = lbmParams.useFlagshipBoundaries
        ? std::max(0.0f, std::min(lbmParams.spongeStrength, 2.0f)) : 0.45f;
    cfg.collisionMode = (int)lbmEffectiveCollisionMode();
    cfg.periodicX = lbmParams.periodicX ? 1 : 0;
    cfg.periodicZ = lbmParams.periodicZ ? 1 : 0;
    const bool hasSdf = ((int)s_lbmSDF.size() == lbmNx * lbmNy * lbmNz);
    cfg.useCurvedBoundary = (lbmParams.useCurvedBoundary && hasSdf) ? 1 : 0;
    cfg.useWallModel = (tm != LBMTurbulenceModel::None && lbmParams.useWallModel && lbmReynolds > 1.0e4f && hasSdf) ? 1 : 0;
    const float rhoPhys = (std::isfinite(airDensity) && airDensity > 0.01f) ? airDensity : 1.225f;
    const float nuPhys = airSutherlandViscosity(airTemperature) / rhoPhys;
    const float dxPhys = std::max(1e-6f, (lbmCellSizeX + lbmCellSizeY + lbmCellSizeZ) / 3.0f);
    cfg.nuOverDy = nuPhys / dxPhys;
    cfg.velScale = std::max(1e-6f, velScale);
    cfg.rhoOut = glm::clamp(std::isfinite(rhoOut) ? rhoOut : 1.0f, 0.94f, 1.06f);
    cfg.sdfHost = (includeSDF && hasSdf) ? s_lbmSDF.data() : nullptr;
    cfg.useFp16 = lbmParams.useGpuFp16 ? 1 : 0;
    cfg.asyncFieldDownload = lbmParams.useGpuAsyncCopy ? 1 : 0;
    const glm::vec3 comWorldEff = s_movingBodyActive ? s_movingComWorld : center;
    cfg.comCell[0] = std::isfinite(comWorldEff.x)
        ? ((comWorldEff.x - lbmMinX) / std::max(1e-6f, lbmCellSizeX))
        : (0.5f * (float)lbmNx);
    cfg.comCell[1] = std::isfinite(comWorldEff.y)
        ? ((comWorldEff.y - lbmMinY) / std::max(1e-6f, lbmCellSizeY))
        : (0.5f * (float)lbmNy);
    cfg.comCell[2] = std::isfinite(comWorldEff.z)
        ? ((comWorldEff.z - lbmMinZ) / std::max(1e-6f, lbmCellSizeZ))
        : (0.5f * (float)lbmNz);
    cfg.movingBodyActive = s_movingBodyActive ? 1 : 0;
    for (int cIdx = 0; cIdx < 4; ++cIdx) {
        for (int rIdx = 0; rIdx < 4; ++rIdx) {
            cfg.movingWorldToBody[cIdx * 4 + rIdx] = s_movingWorldToBody[cIdx][rIdx];
        }
    }
    cfg.movingLinVelLB[0] = s_movingLinVelLB.x;
    cfg.movingLinVelLB[1] = s_movingLinVelLB.y;
    cfg.movingLinVelLB[2] = s_movingLinVelLB.z;
    cfg.movingAngVelLB[0] = s_movingAngVelLB.x;
    cfg.movingAngVelLB[1] = s_movingAngVelLB.y;
    cfg.movingAngVelLB[2] = s_movingAngVelLB.z;
    cfg.domainMin[0] = lbmMinX;
    cfg.domainMin[1] = lbmMinY;
    cfg.domainMin[2] = lbmMinZ;
    cfg.domainCellSize[0] = lbmCellSizeX;
    cfg.domainCellSize[1] = lbmCellSizeY;
    cfg.domainCellSize[2] = lbmCellSizeZ;
    return cfg;
}

bool lbmIsGpuActive() {
    return lbmInitialized && s_gpuLbmActive;
}

bool lbmGetCudaVelocityGrid(CudaLbmVelocityGrid& outGrid) {
    if (!lbmInitialized || lbmNx < 2 || lbmNy < 2 || lbmNz < 2) return false;
    const float cs = std::max(1e-6f, (lbmCellSizeX + lbmCellSizeY + lbmCellSizeZ) / 3.0f);
    int ax = 0, sgn = 1;
    glm::vec3 fdir;
    computeFlowAxis(ax, sgn, fdir);
    float inUx = 0.0f, inUy = 0.0f, inUz = 0.0f;
    computeInletVelocityLB(inUx, inUy, inUz);
    float U0mag = std::sqrt(inUx * inUx + inUy * inUy + inUz * inUz);
    if (!std::isfinite(U0mag) || U0mag < 1e-6f) U0mag = 0.08f;
    const float uMag = std::isfinite(flowSpeed) ? std::max(0.0f, flowSpeed) : 0.0f;
    outGrid.nx = lbmNx;
    outGrid.ny = lbmNy;
    outGrid.nz = lbmNz;
    outGrid.minX = lbmMinX;
    outGrid.minY = lbmMinY;
    outGrid.minZ = lbmMinZ;
    outGrid.cellSize = cs;
    outGrid.velScale = sanitizeVelScale(flowSpeed, U0mag);
    outGrid.freeUx = fdir.x * uMag;
    outGrid.freeUy = fdir.y * uMag;
    outGrid.freeUz = fdir.z * uMag;
    return true;
}

// =====================================================
// Цветовые карты v1.26.0
//
// Карта давления переделана:
//  * диапазон берётся из фактических данных (aeroCpAutoRange) или задаётся вручную,
//    а не зашит как [-3, +1]. Данные LBM ограничены скоростным напором и почти
//    всегда лежат в [-2, +2], поэтому в старом окне невозмущённый поток (Cp = 0)
//    попадал на 75% шкалы и рисовался оранжевым, а всё сжатие сливалось в красный;
//  * схема расходящаяся: Cp = 0 — нейтральный светло-серый, разрежение — холодная
//    ветвь, сжатие — тёплая. Ноль всегда в центре, независимо от асимметрии данных;
//  * схема №2 больше не игнорируется: раньше getRealisticPressureColor обрабатывала
//    только 1 и 3, и выбор «Plasma» для давления ничего не менял.
// =====================================================
namespace {
// Линейная интерполяция по опорным цветам, t ∈ [0,1]
glm::vec3 rampColor(float t, const glm::vec3* stops, int n) {
    if (n <= 0) return glm::vec3(0.5f);
    if (n == 1) return stops[0];
    if (!(t > 0.0f)) return stops[0];
    if (!(t < 1.0f)) return stops[n-1];
    float x = t * (float)(n - 1);
    int i = (int)x;
    if (i >= n - 1) i = n - 2;
    if (i < 0) i = 0;
    float k = x - (float)i;
    glm::vec3 c = stops[i] * (1.0f - k) + stops[i+1] * k;
    if (!std::isfinite(c.x) || !std::isfinite(c.y) || !std::isfinite(c.z)) return glm::vec3(0.5f);
    return c;
}
} // namespace

// v1.30.0 — сумма и импульс равновесных популяций: вынесено из тела решателя,
// чтобы сохранение массы и импульса можно было проверить headless-тестом.
bool lbmEquilibriumMoments(float rho, float ux, float uy, float uz,
                           float* sumFeq, float* momX, float* momY, float* momZ) {
    if (!sumFeq || !momX || !momY || !momZ) return false;
    if (!std::isfinite(rho) || !std::isfinite(ux) || !std::isfinite(uy) || !std::isfinite(uz)) return false;
    float usqr = ux*ux + uy*uy + uz*uz;
    float m = 0.0f, px = 0.0f, py = 0.0f, pz = 0.0f;
    const int numDirs = (int)(sizeof(c) / sizeof(c[0]));   // D3Q19 = 19
    for (int qi = 0; qi < numDirs; ++qi) {
        float feq = computeEquilibriumFast(qi, rho, ux, uy, uz, usqr);
        if (!std::isfinite(feq)) return false;
        m  += feq;
        px += feq * c[qi][0];
        py += feq * c[qi][1];
        pz += feq * c[qi][2];
    }
    *sumFeq = m; *momX = px; *momY = py; *momZ = pz;
    return true;
}

glm::vec3 pressureColorInRange(float cp, float lo, float hi) {
    if (!std::isfinite(cp)) cp = 0.0f;
    if (!std::isfinite(lo) || !std::isfinite(hi) || hi - lo < 1e-4f) { lo = -2.0f; hi = 2.0f; }

    // Последовательные схемы красят по положению во всём диапазоне
    if (aeroColorMap == 1 || aeroColorMap == 2) {
        static const glm::vec3 viridis[5] = {
            glm::vec3(0.267f, 0.004f, 0.329f), glm::vec3(0.229f, 0.322f, 0.545f),
            glm::vec3(0.127f, 0.566f, 0.550f), glm::vec3(0.550f, 0.790f, 0.350f),
            glm::vec3(0.993f, 0.906f, 0.144f)
        };
        static const glm::vec3 plasma[5] = {
            glm::vec3(0.050f, 0.030f, 0.528f), glm::vec3(0.494f, 0.012f, 0.658f),
            glm::vec3(0.798f, 0.280f, 0.470f), glm::vec3(0.973f, 0.585f, 0.254f),
            glm::vec3(0.940f, 0.975f, 0.131f)
        };
        float t = glm::clamp((cp - lo) / (hi - lo), 0.0f, 1.0f);
        return rampColor(t, (aeroColorMap == 1) ? viridis : plasma, 5);
    }

    // Расходящиеся схемы: две независимые ветви от нейтрального цвета
    static const glm::vec3 neutral(0.93f, 0.93f, 0.95f);
    static const glm::vec3 coldRainbow[4] = {
        neutral, glm::vec3(0.55f, 0.82f, 0.94f), glm::vec3(0.15f, 0.45f, 0.85f), glm::vec3(0.03f, 0.10f, 0.60f)
    };
    static const glm::vec3 hotRainbow[4] = {
        neutral, glm::vec3(1.00f, 0.85f, 0.35f), glm::vec3(0.96f, 0.45f, 0.10f), glm::vec3(0.72f, 0.05f, 0.05f)
    };
    static const glm::vec3 coolCold[4] = {
        neutral, glm::vec3(0.60f, 0.79f, 0.92f), glm::vec3(0.26f, 0.45f, 0.80f), glm::vec3(0.09f, 0.15f, 0.58f)
    };
    static const glm::vec3 coolWarm[4] = {
        neutral, glm::vec3(0.96f, 0.70f, 0.60f), glm::vec3(0.86f, 0.30f, 0.22f), glm::vec3(0.55f, 0.02f, 0.10f)
    };
    const bool coolwarm = (aeroColorMap == 3);

    if (cp <= 0.0f) {
        float s = (lo < -1e-6f) ? glm::clamp(cp / lo, 0.0f, 1.0f) : 0.0f;
        return rampColor(s, coolwarm ? coolCold : coldRainbow, 4);
    }
    float s = (hi > 1e-6f) ? glm::clamp(cp / hi, 0.0f, 1.0f) : 0.0f;
    return rampColor(s, coolwarm ? coolWarm : hotRainbow, 4);
}

glm::vec3 getRealisticPressureColor(float cp) {
    float lo = aeroCpAutoRange ? g_cpLo : aeroCpMin;
    float hi = aeroCpAutoRange ? g_cpHi : aeroCpMax;
    return pressureColorInRange(cp, lo, hi);
}

glm::vec3 getVelocityMagnitudeColor(float velMag, float maxVel) {
    if (!std::isfinite(velMag)) velMag = 0;
    if (!std::isfinite(maxVel) || maxVel < 1e-6f) maxVel = 1.0f;
    float t = velMag / maxVel;
    t = glm::clamp(t, 0.0f, 1.0f);

    if (aeroColorMap == 1) {
        if (t < 0.25f) { float k=t/0.25f; return glm::vec3(0.267f, 0.004f+k*0.3f, 0.329f+k*0.2f); }
        else if (t < 0.5f) { float k=(t-0.25f)/0.25f; return glm::vec3(0.229f+k*0.0f, 0.322f+k*0.2f, 0.545f); }
        else if (t < 0.75f) { float k=(t-0.5f)/0.25f; return glm::vec3(0.127f+k*0.4f, 0.566f+k*0.2f, 0.550f-k*0.2f); }
        else { float k=(t-0.75f)/0.25f; return glm::vec3(0.5f+k*0.49f, 0.79f+k*0.1f, 0.3f); }
    } else if (aeroColorMap == 2) {
        if (t < 0.2f) return glm::vec3(t*5.0f*0.1f, t*2.0f, 0.8f);
        else if (t < 0.4f) { float k=(t-0.2f)/0.2f; return glm::vec3(0.1f+k*0.1f, 0.4f+k*0.4f, 0.8f-k*0.2f); }
        else if (t < 0.6f) { float k=(t-0.4f)/0.2f; return glm::vec3(0.2f+k*0.5f, 0.8f, 0.6f-k*0.4f); }
        else if (t < 0.8f) { float k=(t-0.6f)/0.2f; return glm::vec3(0.7f+k*0.3f, 0.8f-k*0.4f, 0.2f); }
        else { float k=(t-0.8f)/0.2f; return glm::vec3(1.0f, 0.4f-k*0.3f, k*0.1f); }
    }

    if (t < 0.15f) return glm::vec3(0, 0, 0.5f + 0.5f*(t/0.15f));
    else if (t < 0.3f) { float k=(t-0.15f)/0.15f; return glm::vec3(0, k, 1); }
    else if (t < 0.45f) { float k=(t-0.3f)/0.15f; return glm::vec3(0, 1, 1-k); }
    else if (t < 0.6f) { float k=(t-0.45f)/0.15f; return glm::vec3(k, 1, 0); }
    else if (t < 0.8f) { float k=(t-0.6f)/0.2f; return glm::vec3(1, 1-k*0.5f, 0); }
    else { float k=(t-0.8f)/0.2f; return glm::vec3(1, 0.5f-0.5f*k, k*0.3f); }
}

glm::vec3 getVorticityColor(float vortMag) {
    if (!std::isfinite(vortMag)) vortMag = 0;
    float t = glm::clamp(vortMag / 20.0f, 0.0f, 1.0f);
    if (t < 0.5f) {
        float k = t*2.0f;
        return glm::vec3(k, k, 1.0f);
    } else {
        float k = (t-0.5f)*2.0f;
        return glm::vec3(1.0f, 1.0f-k, 1.0f-k);
    }
}

glm::vec3 getQCriterionColor(float q) {
    if (!std::isfinite(q)) return glm::vec3(0.5f);
    if (q > 0) {
        float t = glm::clamp(q*10.0f, 0.0f, 1.0f);
        return glm::vec3(1.0f, 0.3f + 0.7f*(1.0f-t), 0.0f);
    } else {
        float t = glm::clamp(-q*5.0f, 0.0f, 1.0f);
        return glm::vec3(0.0f, 0.3f + 0.4f*t, 0.8f + 0.2f*t);
    }
}

glm::vec3 getTKEColor(float tke) {
    if (!std::isfinite(tke)) return glm::vec3(0.5f,0,0.5f);
    float t = glm::clamp(tke*20.0f, 0.0f, 1.0f);
    return glm::vec3(t, t*0.3f, 1.0f-t*0.5f);
}

glm::vec3 getMachColor(float mach) {
    if (!std::isfinite(mach)) return glm::vec3(0.5f);
    float t = glm::clamp(mach / 1.5f, 0.0f, 1.0f);
    if (t < 0.2f) { float k=t/0.2f; return glm::vec3(0, k*0.5f, 0.8f+0.2f*k); }
    else if (t < 0.5f) { float k=(t-0.2f)/0.3f; return glm::vec3(k*0.3f, 0.5f+0.5f*k, 1.0f-k*0.5f); }
    else if (t < 0.75f) { float k=(t-0.5f)/0.25f; return glm::vec3(0.3f+0.7f*k, 1.0f, 0.5f-k*0.5f); }
    else { float k=(t-0.75f)/0.25f; return glm::vec3(1.0f, 1.0f-k*0.8f, k*0.2f); }
}

glm::vec3 getHelicityColor(float helicity) {
    if (!std::isfinite(helicity)) return glm::vec3(0.5f);
    float t = glm::clamp(helicity*0.5f + 0.5f, 0.0f, 1.0f);
    if (t < 0.5f) {
        float k = t*2.0f;
        return glm::vec3(k, k, 1.0f);
    } else {
        float k = (t-0.5f)*2.0f;
        return glm::vec3(1.0f, 1.0f-k, 1.0f-k);
    }
}

glm::vec3 getTotalPressureColor(float pt, float ptInf) {
    if (!std::isfinite(pt) || !std::isfinite(ptInf) || ptInf < 1e-6f) return glm::vec3(0.5f);
    float ratio = pt / ptInf;
    float t = glm::clamp(ratio, 0.0f, 1.2f) / 1.2f;
    if (t < 0.3f) return glm::vec3(0, 0, 0.5f + 0.5f*(t/0.3f));
    else if (t < 0.6f) { float k=(t-0.3f)/0.3f; return glm::vec3(k*0.5f, k, 1.0f-k*0.5f); }
    else if (t < 0.85f) { float k=(t-0.6f)/0.25f; return glm::vec3(0.5f+0.5f*k, 1.0f, 0); }
    else { float k=(t-0.85f)/0.35f; return glm::vec3(1.0f, 1.0f-k*0.5f, 0); }
}

void initLBM() {
    lbmStopAsyncWorker();
    s_cachedCVValid = false;
    s_cachedCVForceN = glm::vec3(0.0f);
    s_memValid = false;
    s_memForceLB = glm::vec3(0.0f);
    s_memMomentLB = glm::vec3(0.0f);
    s_movingBodyActive = false;
    s_movingLinVelWorld = glm::vec3(0.0f);
    s_movingAngVelWorld = glm::vec3(0.0f);
    s_movingLinVelLB = glm::vec3(0.0f);
    s_movingAngVelLB = glm::vec3(0.0f);
    s_prevSolidTmp.clear();
    std::cout << "[LBM] Initializing " << AEROS_VERSION_STRING << "..." << std::endl;
    auto t0 = std::chrono::high_resolution_clock::now();

    // v1.34.0 — ДОМЕН БОЛЬШЕ ОБЪЕКТА.
    //
    // Раньше расчётная область в точности совпадала с воксельным боксом модели.
    // Это значит, что входная граница (равновесие со скоростью потока) стояла на
    // первой же ячейке перед телом, а выходная — на последней ячейке за ним:
    // места для возмущения просто не было, и любой след/вихрь срезался границей.
    // Визуально поле выглядело «нормально», но это было обтекание бесконечно
    // тонкого канала, а не тела в потоке: сопротивление считалось по ячейкам,
    // где ещё не восстановилось давление, а Cp за телом был искажён.
    //
    // Теперь строится стандартная внешняя область: 2L вверх по потоку, 4L вниз,
    // 2.5L по бокам и сверху (L = характерный размер модели). Ячейки объекта не
    // укрупняются: разрешение тела и, значит, Re_LB и силы остаются прежними.
    // Если бюджет памяти не позволяет такую область, паддинг уменьшается
    // ступенями и в журнал пишется фактический размер — без молчаливого
    // «сделаем вид, что домен есть».
    if (g_voxelData.empty() || g_voxNx <= 0) {
        lbmNx = voxelResolution;
        lbmNy = voxelResolution;
        lbmNz = voxelResolution;
        lbmMinX = -1.0f; lbmMaxX = 1.0f;
        lbmMinY = -1.0f; lbmMaxY = 1.0f;
        lbmMinZ = -1.0f; lbmMaxZ = 1.0f;
    } else {
        const int bodyNx = g_voxNx, bodyNy = g_voxNy, bodyNz = g_voxNz;
        float csx = (g_voxMaxX - g_voxMinX) / std::max(1, bodyNx);
        float csy = (g_voxMaxY - g_voxMinY) / std::max(1, bodyNy);
        float csz = (g_voxMaxZ - g_voxMinZ) / std::max(1, bodyNz);
        if (!std::isfinite(csx) || csx < 1e-6f) csx = 0.1f;
        if (!std::isfinite(csy) || csy < 1e-6f) csy = 0.1f;
        if (!std::isfinite(csz) || csz < 1e-6f) csz = 0.1f;

        // Характерный размер: габарит модели, а не диагональ бокса (диагональ
        // раздувала бы домен в 1.7 раза без пользы для физики).
        float Lref = std::max(std::max(g_voxMaxX - g_voxMinX, g_voxMaxY - g_voxMinY),
                              g_voxMaxZ - g_voxMinZ);
        if (!std::isfinite(Lref) || Lref < 1e-6f) Lref = 1.0f;

        int flowAxis, flowSign;
        glm::vec3 fdir;
        computeFlowAxis(flowAxis, flowSign, fdir);

        float padUser = lbmParams.domainPadding;
        if (!std::isfinite(padUser)) padUser = 0.40f;
        padUser = glm::clamp(padUser, 0.0f, 3.0f);

        float padsMin[3], padsMax[3];
        for (int i = 0; i < 3; ++i) {
            if ((i == 0 && lbmParams.periodicX) || (i == 2 && lbmParams.periodicZ)) {
                padsMin[i] = 0.0f;
                padsMax[i] = 0.0f;
                continue;
            }
            const float d = std::isfinite(fdir[i]) ? fdir[i] : 0.0f;
            const float upstream = 2.0f * Lref * std::fabs(d) * padUser;
            const float downstream = 4.0f * Lref * std::fabs(d) * padUser;
            const float lateral = 2.5f * Lref * (1.0f - std::fabs(d)) * padUser;
            padsMin[i] = std::max(d > 0.0f ? upstream : downstream, lateral);
            padsMax[i] = std::max(d > 0.0f ? downstream : upstream, lateral);
        }

        // Бюджет ячеек: сам объект + паддинг. 8M ячеек при D3Q19 и двух наборах
        // популяций — это ~1.2 ГБ, выше уже нет смысла для интерактивного счёта.
        const int MAX_CELLS = 8*1024*1024;
        const float cs[3] = {csx, csy, csz};
        const int bodyN[3] = {bodyNx, bodyNy, bodyNz};
        auto totalFor = [&](float scale) {
            long long total = 1;
            for (int i = 0; i < 3; ++i) {
                int extra = (int)std::lround((padsMin[i] + padsMax[i]) * scale / cs[i]);
                if (extra < 0) extra = 0;
                total *= (long long)(bodyN[i] + extra);
            }
            return total;
        };
        float padScale = 1.0f;
        while (padScale > 0.05f && totalFor(padScale) > MAX_CELLS) padScale *= 0.75f;
        if (totalFor(padScale) > MAX_CELLS) padScale = 0.0f;   // не влезает даже минимум
        if (padScale < 0.999f) {
            char msg[256];
            std::snprintf(msg, sizeof(msg),
                          "LBM: домен урезан бюджетом памяти (%.0f%% паддинга, ожидалось %lld ячеек при лимите %d)",
                          padScale * 100.0f, (long long)totalFor(1.0f), MAX_CELLS);
            DBG_PHYS("%s", msg);
            std::cout << "[LBM] " << msg << std::endl;
        }

        lbmMinX = g_voxMinX - padsMin[0] * padScale;
        lbmMinY = g_voxMinY - padsMin[1] * padScale;
        lbmMinZ = g_voxMinZ - padsMin[2] * padScale;
        int nOut[3];
        for (int i = 0; i < 3; ++i) {
            int extraMin = (int)std::ceil((padsMin[i] * padScale - 1e-9f) / cs[i]);
            int extraMax = (int)std::ceil((padsMax[i] * padScale - 1e-9f) / cs[i]);
            if (padScale <= 0.0f) { extraMin = extraMax = 0; }
            nOut[i] = bodyN[i] + std::max(0, extraMin) + std::max(0, extraMax);
            if (nOut[i] < 8) nOut[i] = 8;
        }
        lbmNx = nOut[0]; lbmNy = nOut[1]; lbmNz = nOut[2];
        // Максимумы выводим из числа ячеек и шага, чтобы шаг остался ровно
        // воксельным: иначе мягкое округление сдвигало поверхность тела
        // относительно маски твёрдых ячеек.
        lbmMaxX = lbmMinX + lbmNx * csx;
        lbmMaxY = lbmMinY + lbmNy * csy;
        lbmMaxZ = lbmMinZ + lbmNz * csz;
        lbmCellSizeX = csx; lbmCellSizeY = csy; lbmCellSizeZ = csz;
        sBodyMin[0] = g_voxMinX; sBodyMin[1] = g_voxMinY; sBodyMin[2] = g_voxMinZ;
        sBodyMax[0] = g_voxMaxX; sBodyMax[1] = g_voxMaxY; sBodyMax[2] = g_voxMaxZ;
        sBodyN[0] = bodyNx; sBodyN[1] = bodyNy; sBodyN[2] = bodyNz;
        sHasBody = true;
    }

    // v1.36.0 — БЕЗ МОЛЧАЛИВОГО УМЕНЬШЕНИЯ СЕТКИ.
    //
    // Было: если домен больше 8M ячеек, все три размера умножались на
    // cbrt(8M/всего), печаталась одна строка в stdout, и расчёт продолжался
    // на другой сетке — но в интерфейсе, отчёте и числе Рейнольдса оставалось
    // исходное разрешение. Пользователь узнавал об этом только из журнала.
    //
    // Теперь решатель НЕ запускается, причина и фактическое число ячеек
    // показываются в окне «Сетка не помещается в память» с кнопкой уменьшения
    // разрешения (тот же путь, что у вокселизации, см. voxel_grid.cpp).
    //
    // Учитываем реальную доступную RAM (membudget::budgetBytes): ~224 Б/ячейку
    // (два набора популяций D3Q19 + 14 вспомогательных полей + SDF/wallDist).
    const unsigned long long lbmBudgetBytes = membudget::budgetBytes();
    const long long budgetCells = (long long)(lbmBudgetBytes / 224ull);
    const long long MAX_CELLS = std::max(65536LL, std::min(8LL * 1024LL * 1024LL, budgetCells));
    const long long totalEst = (long long)lbmNx * (long long)lbmNy * (long long)lbmNz;
    if (totalEst <= 0 || totalEst > MAX_CELLS) {
        const double ratio = (totalEst > 0) ? ((double)MAX_CELLS / (double)totalEst) : 0.25;
        int suggested = (int)std::floor((double)voxelResolution * std::cbrt(ratio));
        suggested = std::max(8, (suggested / 2) * 2);      // чётное и не меньше 8
        char msg[384];
        std::snprintf(msg, sizeof(msg),
                      "Домен LBM %dx%dx%d = %lld ячеек не помещается в лимит %lld "
                      "(бюджет памяти %s). Расчёт не запущен; "
                      "уменьшите разрешение примерно до %d.",
                      lbmNx, lbmNy, lbmNz, totalEst, MAX_CELLS,
                      membudget::formatBytes(lbmBudgetBytes).c_str(), suggested);
        DBG_ERROR("%s", msg);
        std::cout << "[LBM] " << msg << std::endl;
        g_voxelBuildError = msg;
        g_voxelSuggestedRes = suggested;
        g_voxelDialogPending = true;
        lbmNx = lbmNy = lbmNz = 0;
        lbmInitialized = false;
        return;
    }

    if (!(lbmCellSizeX > 1e-6f) || !std::isfinite(lbmCellSizeX))
        lbmCellSizeX = (lbmMaxX - lbmMinX) / std::max(1, lbmNx);
    if (!(lbmCellSizeY > 1e-6f) || !std::isfinite(lbmCellSizeY))
        lbmCellSizeY = (lbmMaxY - lbmMinY) / std::max(1, lbmNy);
    if (!(lbmCellSizeZ > 1e-6f) || !std::isfinite(lbmCellSizeZ))
        lbmCellSizeZ = (lbmMaxZ - lbmMinZ) / std::max(1, lbmNz);
    if (!std::isfinite(lbmCellSizeX) || lbmCellSizeX < 1e-6f) lbmCellSizeX = 0.1f;
    if (!std::isfinite(lbmCellSizeY) || lbmCellSizeY < 1e-6f) lbmCellSizeY = 0.1f;
    if (!std::isfinite(lbmCellSizeZ) || lbmCellSizeZ < 1e-6f) lbmCellSizeZ = 0.1f;

    int total = lbmNx * lbmNy * lbmNz;
    if (total <= 0 || total > 20*1024*1024) {
        std::cout << "[LBM] Invalid total cells: " << total << std::endl;
        DBG_ERROR("LBM: недопустимое число ячеек %d (сетка %dx%dx%d) — решатель не запущен",
                  total, lbmNx, lbmNy, lbmNz);
        lbmNx = lbmNy = lbmNz = 0;
        lbmInitialized = false;
        return;
    }

    auto releaseLbmBuffersOnFail = [&]() {
        auto dropF = [](std::vector<float>& v) { std::vector<float>().swap(v); };
        auto dropC = [](std::vector<char>& v) { std::vector<char>().swap(v); };
        dropF(lbmRho); dropF(lbmUx); dropF(lbmUy); dropF(lbmUz);
        dropF(lbmUxWorld); dropF(lbmUyWorld); dropF(lbmUzWorld);
        dropF(lbmVorticityMag); dropF(lbmQCriterion); dropF(lbmPressure);
        dropF(lbmTKEField); dropF(lbmStrainMag);
        dropF(s_nuT); dropF(s_lbmSDF); dropF(f); dropF(fNext);
        dropC(lbmIsSolid); dropC(lbmIsGround);
        std::vector<unsigned char>().swap(lbmWallDist);
        lbmNx = lbmNy = lbmNz = 0;
        lbmInitialized = false;
    };

    try {
        lbmRho.assign(total, 1.0f);
        lbmUx.assign(total, 0.0f);
        lbmUy.assign(total, 0.0f);
        lbmUz.assign(total, 0.0f);
        lbmUxWorld.assign(total, 0.0f);
        lbmUyWorld.assign(total, 0.0f);
        lbmUzWorld.assign(total, 0.0f);
        lbmVorticityMag.assign(total, 0.0f);
        lbmQCriterion.assign(total, 0.0f);
        lbmPressure.assign(total, 0.0f);
        lbmTKEField.assign(total, 0.0f);
        lbmStrainMag.assign(total, 0.0f);
        lbmIsSolid.assign(total, 0);
        lbmIsGround.assign(total, 0);
        lbmWallDist.assign(total, 255);
        s_nuT.assign(total, 0.0f);
        s_lbmSDF.assign(total, 1e6f);
        f.assign((size_t)total * (size_t)Q, 0.0f);
        fNext.assign((size_t)total * (size_t)Q, 0.0f);
    } catch (const std::bad_alloc& e) {
        std::cout << "[LBM] Allocation failed: " << e.what() << " total=" << total << std::endl;
        DBG_ERROR("LBM: не хватило памяти на сетку %d ячеек (%s) — уменьшите разрешение сетки",
                  total, e.what());
        releaseLbmBuffersOnFail();
        return;
    }

    // Маска твёрдого тела переносится ПО ФИЗИЧЕСКИМ КООРДИНАТАМ центра ячейки.
    // Прежний «nearest»-путь масштабировал индексы пропорционально размеру
    // массива, что после добавления паддинга растянуло бы тело на весь домен:
    // домен стал бы больше, а объект — тоже, и разрешение тела изменилось бы.
    // Ячейки вне воксельного бокса остаются жидкими (свободный поток).
    if (!g_voxelData.empty() && g_voxNx > 0 && g_voxNy > 0 && g_voxNz > 0) {
        const float bx = (g_voxMaxX - g_voxMinX) / (float)g_voxNx;
        const float by = (g_voxMaxY - g_voxMinY) / (float)g_voxNy;
        const float bz = (g_voxMaxZ - g_voxMinZ) / (float)g_voxNz;
        const int* vox = g_voxelData.data();
        const int voxTotal = (int)g_voxelData.size();
        #ifdef _OPENMP
        #pragma omp parallel for
        #endif
        for (int z = 0; z < lbmNz; ++z) {
            const float pz = lbmMinZ + (z + 0.5f) * lbmCellSizeZ;
            int gz = (int)std::floor((pz - g_voxMinZ) / (bz > 1e-9f ? bz : 1e-9f));
            for (int y = 0; y < lbmNy; ++y) {
                const float py = lbmMinY + (y + 0.5f) * lbmCellSizeY;
                int gy = (int)std::floor((py - g_voxMinY) / (by > 1e-9f ? by : 1e-9f));
                for (int x = 0; x < lbmNx; ++x) {
                    const float px = lbmMinX + (x + 0.5f) * lbmCellSizeX;
                    int gx = (int)std::floor((px - g_voxMinX) / (bx > 1e-9f ? bx : 1e-9f));
                    if (gx < 0 || gx >= g_voxNx || gy < 0 || gy >= g_voxNy || gz < 0 || gz >= g_voxNz)
                        continue;                      // вне тела — свободный поток
                    int gIdx = (gz*g_voxNy + gy)*g_voxNx + gx;
                    if (gIdx < 0 || gIdx >= voxTotal) continue;
                    lbmIsSolid[(z*lbmNy + y)*lbmNx + x] = (vox[gIdx] == 1) ? 1 : 0;
                    if (gIdx < (int)g_distanceField.size()) {
                        float d = g_distanceField[gIdx];
                        s_lbmSDF[(z*lbmNy + y)*lbmNx + x] = std::isfinite(d) ? d : ((vox[gIdx] == 1) ? -0.5f : 0.5f);
                    }
                }
            }
        }
    }

    if (aeroGroundEffect || lbmParams.useGround) {
        float groundY = g_voxMinY + aeroGroundHeight;
        if (lbmParams.useGround) groundY = g_voxMinY + lbmParams.groundHeight;
        if (!std::isfinite(groundY)) groundY = g_voxMinY;
        int gy0 = (int)((groundY - lbmMinY) / lbmCellSizeY);
        if (gy0 < 0) gy0 = 0;
        if (gy0 >= lbmNy) gy0 = lbmNy-1;
        #ifdef _OPENMP
        #pragma omp parallel for
        #endif
        for (int z = 0; z < lbmNz; ++z) {
            for (int y = 0; y <= gy0; ++y) {
                for (int x = 0; x < lbmNx; ++x) {
                    int cell = (z*lbmNy + y)*lbmNx + x;
                    if (!lbmIsSolid[cell]) lbmIsGround[cell] = 1;
                }
            }
        }
        std::cout << "[LBM] Ground enabled at Y=" << groundY << " cells 0.." << gy0 << std::endl;
    }

    // v1.36.0 — средние по домену считаются по жидкости, а не по всем ячейкам
    // (см. комментарий у sFluidCells).
    // ---- расстояние до стенки: двухпроходный чамфер (6-соседство) ----
    // Точное манхэттенское расстояние, O(N) за проход, кэш-дружелюбно.
    std::fill(lbmWallDist.begin(), lbmWallDist.end(), (unsigned char)255);
    for (int cell = 0; cell < total; ++cell)
        if (lbmIsSolid[cell] || lbmIsGround[cell]) lbmWallDist[cell] = 0;
    for (int z = 0; z < lbmNz; ++z)
        for (int y = 0; y < lbmNy; ++y) {
            const int row = (z*lbmNy + y)*lbmNx;
            for (int x = 0; x < lbmNx; ++x) {
                unsigned char d = lbmWallDist[row + x];
                if (d == 0) continue;
                if (x > 0 && lbmWallDist[row + x - 1] + 1 < d) d = lbmWallDist[row + x - 1] + 1;
                if (y > 0 && lbmWallDist[row - lbmNx + x] + 1 < d) d = lbmWallDist[row - lbmNx + x] + 1;
                if (z > 0 && lbmWallDist[row - lbmNx*lbmNy + x] + 1 < d) d = lbmWallDist[row - lbmNx*lbmNy + x] + 1;
                lbmWallDist[row + x] = d;
            }
        }
    for (int z = lbmNz-1; z >= 0; --z)
        for (int y = lbmNy-1; y >= 0; --y) {
            const int row = (z*lbmNy + y)*lbmNx;
            for (int x = lbmNx-1; x >= 0; --x) {
                unsigned char d = lbmWallDist[row + x];
                if (d == 0) continue;
                if (x < lbmNx-1 && lbmWallDist[row + x + 1] + 1 < d) d = lbmWallDist[row + x + 1] + 1;
                if (y < lbmNy-1 && lbmWallDist[row + lbmNx + x] + 1 < d) d = lbmWallDist[row + lbmNx + x] + 1;
                if (z < lbmNz-1 && lbmWallDist[row + lbmNx*lbmNy + x] + 1 < d) d = lbmWallDist[row + lbmNx*lbmNy + x] + 1;
                lbmWallDist[row + x] = d;
            }
        }

    sFluidCells = 0;
    for (int cell = 0; cell < total; ++cell)
        if (!lbmIsSolid[cell] && !lbmIsGround[cell]) ++sFluidCells;
    if (sFluidCells < 1) sFluidCells = 1;

    float inUx, inUy, inUz;
    computeInletVelocityLB(inUx, inUy, inUz);
    const float initScale = (!lbmParams.autoWarmup && lbmParams.rampSteps > 0 && !lbmParams.periodicX) ? 0.15f : 1.0f;
    const float initUx = inUx * initScale;
    const float initUy = inUy * initScale;
    const float initUz = inUz * initScale;
    std::cout << "[LBM] Inlet LB velocity: (" << inUx << "," << inUy << "," << inUz << ") total=" << total << std::endl;

    float* fPtr = f.data();
    char* solidPtr = lbmIsSolid.data();
    char* groundPtr = lbmIsGround.data();

    #ifdef _OPENMP
    #pragma omp parallel for
    #endif
    for (int cell = 0; cell < total; ++cell) {
        float rho = 1.0f;
        float ux = 0, uy = 0, uz = 0;
        if (!solidPtr[cell] && !groundPtr[cell]) { ux = initUx; uy = initUy; uz = initUz; }
        // v1.19.0: divergence-free турбулентность через curl векторного потенциала
        if (lbmParams.inletTurbulence > 0.001f && !solidPtr[cell] && !groundPtr[cell]) {
            float turb = lbmParams.inletTurbulence * 0.04f;
            int x = cell % lbmNx;
            int y = (cell / lbmNx) % lbmNy;
            int z = cell / (lbmNx*lbmNy);
            float fx = (float)x / lbmNx * 6.28f, fy = (float)y / lbmNy * 6.28f, fz = (float)z / lbmNz * 6.28f;
            // Векторный потенциал A = (sin(fy+fz), sin(fz+fx), sin(fx+fy))
            // Значения самого потенциала A не нужны — curl считается через производные
            // curl A — дивергенция-free: (dAz/dy - dAy/dz, dAx/dz - dAz/dx, dAy/dx - dAx/dy)
            // Производные через cos
            float dAzdy = cosf(fx*1.2f + fy*0.8f) * 0.8f;
            float dAydz = cosf(fz*1.1f + fx*0.9f) * 1.1f;
            float dAxdz = cosf(fy*1.3f + fz*0.7f) * 0.7f;
            float dAzdx = cosf(fx*1.2f + fy*0.8f) * 1.2f;
            float dAydx = cosf(fz*1.1f + fx*0.9f) * 0.9f;
            float dAxdy = cosf(fy*1.3f + fz*0.7f) * 1.3f;
            float rx = (dAzdy - dAydz) * turb;
            float ry = (dAxdz - dAzdx) * turb;
            float rz = (dAydx - dAxdy) * turb;
            glm::vec3 flowDir(inUx, inUy, inUz);
            float fLen = sqrtf(inUx*inUx+inUy*inUy+inUz*inUz);
            if (fLen > 1e-6f) {
                flowDir /= fLen;
                glm::vec3 turbVec(rx,ry,rz);
                float along = glm::dot(turbVec, flowDir);
                turbVec -= flowDir * along; // только поперек
                ux += turbVec.x; uy += turbVec.y; uz += turbVec.z;
            }
        }
        float usqr = ux*ux + uy*uy + uz*uz;
        if (usqr > 0.09f) {
            float scale = sqrtf(0.09f / usqr);
            ux *= scale; uy *= scale; uz *= scale;
            usqr = ux*ux + uy*uy + uz*uz;
        }
        // v1.40.0 — Настоящая SoA-раскладка: популяции лежат по направлениям (f[q*N + cell]).
        for (int qi = 0; qi < Q; ++qi) {
            fPtr[(size_t)qi * (size_t)total + (size_t)cell] = computeEquilibriumFast(qi, rho, ux, uy, uz, usqr);
        }
    }

    // v1.19.0 Physics Logic Fix — Sutherland + tau из объекта, не домена.
    // ИСПРАВЛЕНО: airTemperature уже в кельвинах (atmosphere.h), а здесь к ней
    // прибавлялось 273.15 — температура удваивалась по шкале Цельсия, вязкость
    // получалась на 58% больше (2.82e-5 вместо 1.79e-5 при 288.15 K), отсюда
    // заниженный RePhys, завышенная nuPhys и другой tau решателя. Теперь формула
    // одна на весь проект — airSutherlandViscosity() в flow_field.h.
    float muSuth = airSutherlandViscosity(airTemperature);

    float L = maxDim;
    if (L < 1e-6f) L = 1.0f;
    float rho = airDensity;
    if (!std::isfinite(rho) || rho < 0.01f) rho = 1.225f;
    float nuPhys = muSuth / rho;

    float U0tmp = std::sqrt(inUx*inUx + inUy*inUy + inUz*inUz);
    if (!std::isfinite(U0tmp) || U0tmp < 1e-6f) U0tmp = 0.08f;
    float RePhys = rho * flowSpeed * L / muSuth;
    if (!std::isfinite(RePhys) || RePhys < 1.0f) RePhys = 1e4f;

    // L_LB — размер объекта в решеточных единицах, не домена
    // L_phys / cellSize = maxDim / cellSizeX
    float cellSizeAvg = (lbmCellSizeX + lbmCellSizeY + lbmCellSizeZ) / 3.0f;
    if (cellSizeAvg < 1e-6f) cellSizeAvg = L / lbmNx;
    float L_LB = L / cellSizeAvg; // объект в клетках
    if (L_LB < 5.0f) L_LB = 5.0f;
    if (L_LB > 200.0f) L_LB = 200.0f;
    // ---- v1.34.0: связка Re <-> tau без подмены результата ----------------
    //
    // Сколько вязкости нужно, чтобы точно воспроизвести физический Re при
    // текущем разрешении:
    //     nu_LB = U0 * L_LB / Re_phys,   tau = 0.5 + nu_LB / cs2
    // Для реального самолёта (Re ~ 1e6) и сетки в десятки ячеек это даёт
    // tau = 0.5 + ~1e-6, то есть состояние, в котором явная схема BGK
    // неустойчива. Решётка физически не в состоянии разрешить такой Re — это
    // ограничение метода, а не настройка.
    //
    // Раньше в этом месте стояла тихая подстановка: если tau из физики < 0.52,
    // бралась пользовательская tau, но в отчёте всё равно печатался физический
    // Re. Пользователь видел Re = 1.9e6, а рассчитывалось течение с Re ~ 100:
    // числа в отчёте не имели отношения к тому, что моделировалось.
    //
    // Теперь оба числа считаются и показываются явно:
    //   Re_phys — что обтекается (по Сазерленду и скорости потока);
    //   Re_LB   — что реально разрешает решётка при выбранной tau.
    // Если они расходятся, это видно в журнале, панели и отчёте, а не спрятано.
    const float tauMin = 0.51f, tauMax = 1.5f;   // предел устойчивости явной BGK
    float nuLB_fromRe = (U0tmp * L_LB) / RePhys;
    float tauFromPhys = nuLB_fromRe / cs2 + 0.5f;
    if (!std::isfinite(tauFromPhys)) tauFromPhys = tauMax;

    float tauFinal;
    if (lbmParams.autoViscosity) {
        tauFinal = glm::clamp(tauFromPhys, tauMin, tauMax);
        if (tauFromPhys < tauMin) {
            DBG_PHYS("LBM: Re_phys %.0f при сетке L_LB=%.1f и U0=%.3f требует tau=%.6f ниже предела "
                     "устойчивости %.2f — расчёт идёт при tau=%.3f (Re_LB=%.0f); "
                     "разрешить Re_phys можно только измельчением сетки",
                     RePhys, L_LB, U0tmp, tauFromPhys, tauMin, tauFinal,
                     U0tmp * L_LB / std::max(1e-12f, (tauFinal - 0.5f) * cs2));
        }
    } else {
        tauFinal = lbmParams.tau;
        if (!std::isfinite(tauFinal)) tauFinal = 0.6f;
        tauFinal = glm::clamp(tauFinal, tauMin, tauMax);
    }

    lbmParams.tau = tauFinal;
    lbmParams.viscosity = (lbmParams.tau - 0.5f) * cs2;
    lbmParams.U0 = U0tmp;

    {
        const float nuLB_actual = (tauFinal - 0.5f) * cs2;
        lbmReynoldsLB = (nuLB_actual > 1e-12f) ? (U0tmp * L_LB / nuLB_actual) : 0.0f;
        if (!std::isfinite(lbmReynoldsLB)) lbmReynoldsLB = 0.0f;
    }

    lbmCurrentStep = 0;
    lbmConverged = false;
    lbmCdConverged = false;
    lbmCdLastDelta = 1.0f;
    s_syncMassIntegral = 0.0f;
    s_autoStopPrevCd = 0.0f;
    s_autoStopHasPrev = false;
    s_autoStopStableTicks = 0;
    lbmInitialized = true;
    lbmAvgRho = 1.0f;
    lbmAvgKineticEnergy = initUx*initUx + initUy*initUy + initUz*initUz;
    lbmMaxVelocityLB = std::sqrt(lbmAvgKineticEnergy);
    lbmMaxVelocityWorld = flowSpeed * initScale;
    lbmTKE = 0.0f;
    lbmConvergence = 0.0f;
    lbmResidualRho = 0.0f;
    lbmNegativePops = 0;
    lbmBadPops = 0;
    lbmRhoOutOfRange = 0;
    lbmRhoNonFinite = 0;
    lbmULimited = 0;
    // Решатель запустился — снимаем статус «сетка не влезла», если он остался
    // от предыдущей попытки с другим разрешением.
    g_voxelBuildError.clear();
    g_voxelSuggestedRes = 0;
    g_voxelDialogPending = false;

    // ---- v1.34.0: перекрытие домена телом -------------------------------
    // Отношение фронтальной площади к площади сечения домена. Величина не
    // «для красоты»: при большом перекрытии границы домена сами поджимают
    // поток (как стенки аэродинамической трубы), и Cd растёт вместе с
    // размером модели, а не отражает её форму. Теперь это видно сразу.
    {
        lbmBlockageRatio = 0.0f;
        int ax, sgn;
        glm::vec3 fd;
        computeFlowAxis(ax, sgn, fd);
        float sectionArea = 0.0f;
        if (ax == 0) sectionArea = (lbmNy * lbmCellSizeY) * (lbmNz * lbmCellSizeZ);
        else if (ax == 1) sectionArea = (lbmNx * lbmCellSizeX) * (lbmNz * lbmCellSizeZ);
        else sectionArea = (lbmNx * lbmCellSizeX) * (lbmNy * lbmCellSizeY);
        float frontal = computeLBMRefArea();
        if (std::isfinite(sectionArea) && sectionArea > 1e-9f &&
            std::isfinite(frontal) && frontal > 0.0f) {
            lbmBlockageRatio = frontal / sectionArea;
            if (lbmBlockageRatio > 0.05f) {
                std::cout << "[LBM] Blockage ratio " << (lbmBlockageRatio * 100.0f)
                          << "% (>5%) — границы домена влияют на силы; увеличьте domainPadding"
                          << std::endl;
                DBG_PHYS("LBM: перекрытие домена %.1f%% (>5%%) — Cd/Cl зависят от размера области; "
                         "увеличьте масштаб паддинга или уменьшите разрешение",
                         lbmBlockageRatio * 100.0f);
            }
        }
    }

    lbmReynolds = RePhys;
    aeroReNumber = lbmReynolds;
    s_maxNuTRatio = 0.0f;
    s_lastEnstrophy = 0.0f;
    s_lastResidualU = 0.0f;
    s_didWarmup = false;
    rebuildLBMTiles();

    s_gpuLbmActive = false;
    if (lbmParams.useGPU && !thermalParams.enabled && cudaLbmAvailable()) {
        std::vector<unsigned char> solidMask((size_t)total, 0);
        for (int i = 0; i < total; ++i)
            solidMask[(size_t)i] = (unsigned char)((lbmIsSolid[(size_t)i] ? 1u : 0u) |
                                                   (lbmIsGround[(size_t)i] ? 2u : 0u));
        int axG = 0, sgnG = 1;
        glm::vec3 fdG;
        computeFlowAxis(axG, sgnG, fdG);
        const float u0G = std::sqrt(initUx * initUx + initUy * initUy + initUz * initUz);
        const float velScaleG = sanitizeVelScale(flowSpeed, (u0G > 1e-6f) ? u0G : 0.08f);
        CudaLbmConfig cfg = makeCudaLbmConfig(lbmParams.tau, initUx, initUy, initUz, axG, sgnG, velScaleG, 1.0f, true);
        if (cudaLbmInit(solidMask.data(), f.data(), &cfg)) {
            s_gpuLbmActive = true;
            DBG_PHYS("LBM: CUDA D3Q19 GPU-бэкенд активен (%dx%dx%d)", lbmNx, lbmNy, lbmNz);
        } else {
            char cErr[512] = {0};
            if (cudaConsumeError(cErr, sizeof(cErr)))
                DBG_PHYS("LBM CUDA init fallback -> CPU: %s", cErr);
        }
    }

    {
        int axInit, sgnInit;
        glm::vec3 fdInit;
        computeFlowAxis(axInit, sgnInit, fdInit);
        sInitFlowSpeed = flowSpeed;
        sInitAz = flowAzimuth;
        sInitEl = flowElevation;
        sInitFlowAxis = axInit;
        sInitFlowSign = sgnInit;
        sInitGroundEn = aeroGroundEffect;
        sInitGroundH = aeroGroundHeight;
        sInitUseGround = lbmParams.useGround;
        sInitGroundHeight = lbmParams.groundHeight;
        sInitAirDensity = airDensity;
    }

    auto t1 = std::chrono::high_resolution_clock::now();
    lbmTimeMs = std::chrono::duration<float, std::milli>(t1-t0).count();
    std::cout << "[LBM] Initialized " << AEROS_VERSION_STRING << ": " << lbmNx << "x" << lbmNy << "x" << lbmNz << " = " << total
              << " mu=" << muSuth << " nuPhys=" << nuPhys
              << " cells, tau=" << lbmParams.tau << " nu=" << lbmParams.viscosity
              << " Re_phys=" << lbmReynolds << " Re_LB=" << lbmReynoldsLB
              << " (" << (lbmParams.autoViscosity ? "auto" : "user tau") << ")"
              << " in " << lbmTimeMs << " ms"
#ifdef _OPENMP
              << " [OpenMP " << omp_get_max_threads() << " threads]"
#endif
              << std::endl;
    DBG_PHYS("LBM инициализирован: сетка %dx%dx%d (%d ячеек), tau %.4f, nu %.6f, Re_phys %.1f, Re_LB %.1f, время %.1f мс",
             lbmNx, lbmNy, lbmNz, total, lbmParams.tau, lbmParams.viscosity, lbmReynolds, lbmReynoldsLB, lbmTimeMs);

    // v1.37.0 — теплоперенос инициализируется ПОСЛЕ выбора tau: модуль берёт
    // готовую вязкость решателя, а не свою копию, иначе Pr считался бы от
    // одного nu, а поток жил бы с другим.
    if (thermalParams.enabled) {
        std::vector<char> mask(lbmIsSolid.begin(), lbmIsSolid.end());
        for (size_t i = 0; i < mask.size() && i < lbmIsGround.size(); ++i)
            if (lbmIsGround[i]) mask[i] = 1;
        if (!thermalInit(lbmNx, lbmNy, lbmNz, mask, lbmParams.viscosity)) {
            DBG_ERROR("тепло: модуль не инициализирован на сетке %dx%dx%d — расчёт пойдёт без теплопереноса",
                      lbmNx, lbmNy, lbmNz);
            thermalParams.enabled = false;
        }
    }

    // v1.40.0 — Быстрый прогрев с 2x грубой сетки (Coarse-to-Fine) для внешнего обтекания:
    // убирает холодный акустический удар на старте и сразу формирует след/давление.
    if (lbmParams.autoWarmup && U0tmp > 1e-4f && !lbmParams.periodicX &&
        !thermalParams.enabled && lbmNx >= 16 && lbmNy >= 16 && lbmNz >= 16) {
        lbmWarmupCoarseToFine(100);
    }
}

void lbmWarmupCoarseToFine(int coarseSteps) {
    if (!lbmInitialized || coarseSteps <= 0) return;
    if (lbmNx < 12 || lbmNy < 12 || lbmNz < 12) return;
    const int total = lbmNx * lbmNy * lbmNz;
    if ((int)lbmRho.size() != total || (int)f.size() != total * Q) return;

    auto wt0 = std::chrono::high_resolution_clock::now();

    const int cNx = std::max(8, lbmNx / 2);
    const int cNy = std::max(8, lbmNy / 2);
    const int cNz = std::max(8, lbmNz / 2);
    const int cTotal = cNx * cNy * cNz;

    float inUx, inUy, inUz;
    computeInletVelocityLB(inUx, inUy, inUz);
    float U0mag = std::sqrt(inUx*inUx + inUy*inUy + inUz*inUz);
    if (!std::isfinite(U0mag) || U0mag < 1e-5f) return;

    int flowAxis, flowSign;
    glm::vec3 flowDir;
    computeFlowAxis(flowAxis, flowSign, flowDir);

    std::vector<char> cSolid(cTotal, 0);
    const float sxScale = (float)lbmNx / (float)cNx;
    const float syScale = (float)lbmNy / (float)cNy;
    const float szScale = (float)lbmNz / (float)cNz;

    for (int cz = 0; cz < cNz; ++cz) {
        for (int cy = 0; cy < cNy; ++cy) {
            for (int cx = 0; cx < cNx; ++cx) {
                int fx0 = std::min(lbmNx - 1, (int)(cx * sxScale));
                int fx1 = std::min(lbmNx - 1, (int)((cx + 1) * sxScale - 0.01f));
                int fy0 = std::min(lbmNy - 1, (int)(cy * syScale));
                int fy1 = std::min(lbmNy - 1, (int)((cy + 1) * syScale - 0.01f));
                int fz0 = std::min(lbmNz - 1, (int)(cz * szScale));
                int fz1 = std::min(lbmNz - 1, (int)((cz + 1) * szScale - 0.01f));
                int solidCnt = 0;
                int subCnt = 0;
                for (int fz = fz0; fz <= fz1; ++fz)
                    for (int fy = fy0; fy <= fy1; ++fy)
                        for (int fx = fx0; fx <= fx1; ++fx) {
                            int fc = (fz * lbmNy + fy) * lbmNx + fx;
                            if (lbmIsSolid[fc] || lbmIsGround[fc]) solidCnt++;
                            subCnt++;
                        }
                // Не перекрываем граничные плоскости входа/выхода
                bool isInOut = (flowAxis == 0 && (cx == 0 || cx == cNx - 1)) ||
                               (flowAxis == 1 && (cy == 0 || cy == cNy - 1)) ||
                               (flowAxis == 2 && (cz == 0 || cz == cNz - 1));
                if (!isInOut && subCnt > 0 && solidCnt * 2 >= subCnt) {
                    cSolid[(cz * cNy + cy) * cNx + cx] = 1;
                }
            }
        }
    }

    std::vector<float> cf((size_t)Q * cTotal, 0.0f);
    std::vector<float> cfNext((size_t)Q * cTotal, 0.0f);
    std::vector<float> cRho(cTotal, 1.0f);
    std::vector<float> cUx(cTotal, 0.0f);
    std::vector<float> cUy(cTotal, 0.0f);
    std::vector<float> cUz(cTotal, 0.0f);

    const float tauCoarse = std::max(0.56f, std::min(1.4f, 0.5f + 0.5f * (lbmParams.tau - 0.5f) + 0.04f));
    const float invTau = 1.0f / tauCoarse;
    const int rampN = std::max(1, coarseSteps / 4);

    {
        const float u0x = inUx * 0.25f, u0y = inUy * 0.25f, u0z = inUz * 0.25f;
        const float usqr0 = u0x*u0x + u0y*u0y + u0z*u0z;
        for (int cell = 0; cell < cTotal; ++cell) {
            float ux = cSolid[cell] ? 0.0f : u0x;
            float uy = cSolid[cell] ? 0.0f : u0y;
            float uz = cSolid[cell] ? 0.0f : u0z;
            float us = cSolid[cell] ? 0.0f : usqr0;
            cUx[cell] = ux; cUy[cell] = uy; cUz[cell] = uz;
            for (int qi = 0; qi < Q; ++qi)
                cf[(size_t)qi * cTotal + cell] = equilibriumKernel(qi, 1.0f, ux, uy, uz, us);
        }
    }

    static const int reflY[19] = { 0, 1,2, 4,3, 5,6, 9,10,7,8, 11,12,13,14, 17,18,15,16 };
    static const int reflZ[19] = { 0, 1,2, 3,4, 6,5, 7,8,9,10, 13,14,11,12, 17,18,15,16 };
    int cOffQ[19];
    for (int qi = 0; qi < Q; ++qi)
        cOffQ[qi] = -(c[qi][2]*cNy*cNx) - c[qi][1]*cNx - c[qi][0];

    for (int s = 0; s < coarseSteps; ++s) {
        float rf = (s < rampN) ? (0.25f + 0.75f * 0.5f * (1.0f - cosf(3.14159265f * (float)(s + 1) / (float)rampN))) : 1.0f;
        float sInUx = inUx * rf, sInUy = inUy * rf, sInUz = inUz * rf;
        float sInUsqr = sInUx*sInUx + sInUy*sInUy + sInUz*sInUz;

        float* __restrict cfPtr = cf.data();
        float* __restrict cfNextPtr = cfNext.data();

        #ifdef _OPENMP
        #pragma omp parallel for schedule(static)
        #endif
        for (int cell = 0; cell < cTotal; ++cell) {
            if (cSolid[cell]) {
                cRho[cell] = 1.0f; cUx[cell] = 0.0f; cUy[cell] = 0.0f; cUz[cell] = 0.0f;
                continue;
            }
            float fLoc[19];
            for (int qi = 0; qi < Q; ++qi) fLoc[qi] = cfPtr[(size_t)qi * cTotal + cell];
            float rho = 0.0f, ux = 0.0f, uy = 0.0f, uz = 0.0f;
            for (int qi = 0; qi < Q; ++qi) {
                float fi = fLoc[qi];
                rho += fi;
                ux += fi * (float)c[qi][0];
                uy += fi * (float)c[qi][1];
                uz += fi * (float)c[qi][2];
            }
            if (!std::isfinite(rho) || rho < 0.5f || rho > 1.5f) {
                rho = 1.0f; ux = sInUx; uy = sInUy; uz = sInUz;
            } else {
                float invR = 1.0f / rho;
                ux *= invR; uy *= invR; uz *= invR;
            }
            float usqr = ux*ux + uy*uy + uz*uz;
            if (usqr > 0.09f) {
                float sc = sqrtf(0.09f / usqr);
                ux *= sc; uy *= sc; uz *= sc; usqr = 0.09f;
            }
            cRho[cell] = rho; cUx[cell] = ux; cUy[cell] = uy; cUz[cell] = uz;
            float locInvTau = invTau;
            const int cSponge = 4;
            int cx = cell % cNx, cy = (cell / cNx) % cNy, cz = cell / (cNx * cNy);
            int distOut = (flowAxis == 0) ? ((flowSign > 0) ? (cNx - 1 - cx) : cx)
                        : (flowAxis == 1) ? ((flowSign > 0) ? (cNy - 1 - cy) : cy)
                                          : ((flowSign > 0) ? (cNz - 1 - cz) : cz);
            if (distOut >= 0 && distOut < cSponge) {
                float xi = 1.0f - (float)distOut / (float)cSponge;
                locInvTau = 1.0f / std::min(1.8f, tauCoarse + 0.6f * xi * xi);
            }
            for (int qi = 0; qi < Q; ++qi) {
                float eq = equilibriumKernel(qi, rho, ux, uy, uz, usqr);
                cfPtr[(size_t)qi * cTotal + cell] = fLoc[qi] - (fLoc[qi] - eq) * locInvTau;
            }
        }

        #ifdef _OPENMP
        #pragma omp parallel for schedule(static)
        #endif
        for (int cz = 0; cz < cNz; ++cz) {
            for (int cy = 0; cy < cNy; ++cy) {
                const int row = (cz * cNy + cy) * cNx;
                for (int cx = 0; cx < cNx; ++cx) {
                    const int dest = row + cx;
                    if (cSolid[dest]) continue;
                    bool interior = (cx > 0 && cx < cNx - 1 && cy > 0 && cy < cNy - 1 && cz > 0 && cz < cNz - 1);
                    if (interior) {
                        for (int qi = 0; qi < Q; ++qi) {
                            const int src = dest + cOffQ[qi];
                            cfNextPtr[(size_t)qi * cTotal + dest] = cSolid[src]
                                ? cfPtr[(size_t)opp[qi] * cTotal + dest]
                                : cfPtr[(size_t)qi * cTotal + src];
                        }
                    } else {
                        for (int qi = 0; qi < Q; ++qi) {
                            int sx = cx - c[qi][0], sy = cy - c[qi][1], sz = cz - c[qi][2];
                            if (sx < 0 || sx >= cNx || sy < 0 || sy >= cNy || sz < 0 || sz >= cNz) {
                                bool oobX = (sx < 0 || sx >= cNx);
                                bool oobY = (sy < 0 || sy >= cNy);
                                bool oobZ = (sz < 0 || sz >= cNz);
                                if (!oobX && oobY && !oobZ) {
                                    cfNextPtr[(size_t)qi * cTotal + dest] = cfPtr[(size_t)reflY[qi] * cTotal + dest];
                                } else if (!oobX && !oobY && oobZ) {
                                    cfNextPtr[(size_t)qi * cTotal + dest] = cfPtr[(size_t)reflZ[qi] * cTotal + dest];
                                } else if (!oobX && oobY && oobZ) {
                                    cfNextPtr[(size_t)qi * cTotal + dest] = cfPtr[(size_t)reflY[reflZ[qi]] * cTotal + dest];
                                } else {
                                    cfNextPtr[(size_t)qi * cTotal + dest] = cfPtr[(size_t)qi * cTotal + dest];
                                }
                            } else {
                                int src = (sz * cNy + sy) * cNx + sx;
                                cfNextPtr[(size_t)qi * cTotal + dest] = cSolid[src]
                                    ? cfPtr[(size_t)opp[qi] * cTotal + dest]
                                    : cfPtr[(size_t)qi * cTotal + src];
                            }
                        }
                    }
                }
            }
        }

        // Граничные условия на грубой сетке (неэквилибриумный выход с якорем rho=1.0)
        for (int cz = 0; cz < cNz; ++cz) {
            for (int cy = 0; cy < cNy; ++cy) {
                for (int cx = 0; cx < cNx; ++cx) {
                    bool isIn = false, isOut = false;
                    if (flowAxis == 0) { isIn = (flowSign > 0) ? (cx == 0) : (cx == cNx-1); isOut = (flowSign > 0) ? (cx == cNx-1) : (cx == 0); }
                    else if (flowAxis == 1) { isIn = (flowSign > 0) ? (cy == 0) : (cy == cNy-1); isOut = (flowSign > 0) ? (cy == cNy-1) : (cy == 0); }
                    else { isIn = (flowSign > 0) ? (cz == 0) : (cz == cNz-1); isOut = (flowSign > 0) ? (cz == cNz-1) : (cz == 0); }
                    if (!isIn && !isOut) continue;
                    int cell = (cz * cNy + cy) * cNx + cx;
                    if (cSolid[cell]) continue;
                    int nx = cx + (isIn ? (flowAxis == 0 ? flowSign : 0) : -(flowAxis == 0 ? flowSign : 0));
                    int ny = cy + (isIn ? (flowAxis == 1 ? flowSign : 0) : -(flowAxis == 1 ? flowSign : 0));
                    int nz = cz + (isIn ? (flowAxis == 2 ? flowSign : 0) : -(flowAxis == 2 ? flowSign : 0));
                    int nb = (nz * cNy + ny) * cNx + nx;
                    if (isIn) {
                        float rhoNb = 1.0f;
                        if (nb >= 0 && nb < cTotal && !cSolid[nb]) {
                            float r = 0.0f;
                            for (int qi = 0; qi < Q; ++qi) r += cfNextPtr[(size_t)qi * cTotal + nb];
                            if (std::isfinite(r) && r > 0.9f && r < 1.1f) rhoNb = r;
                        }
                        for (int qi = 0; qi < Q; ++qi)
                            cfNextPtr[(size_t)qi * cTotal + cell] = equilibriumKernel(qi, rhoNb, sInUx, sInUy, sInUz, sInUsqr);
                    } else {
                        if (nb >= 0 && nb < cTotal && !cSolid[nb]) {
                            float rNb = 0.0f, uxNb = 0.0f, uyNb = 0.0f, uzNb = 0.0f;
                            for (int qi = 0; qi < Q; ++qi) {
                                float v = cfNextPtr[(size_t)qi * cTotal + nb];
                                rNb += v; uxNb += v * (float)c[qi][0]; uyNb += v * (float)c[qi][1]; uzNb += v * (float)c[qi][2];
                            }
                            if (!std::isfinite(rNb) || rNb < 0.8f || rNb > 1.2f) { rNb = 1.0f; uxNb = sInUx; uyNb = sInUy; uzNb = sInUz; }
                            else { float invR = 1.0f / rNb; uxNb *= invR; uyNb *= invR; uzNb *= invR; }
                            float usNb = uxNb*uxNb + uyNb*uyNb + uzNb*uzNb;
                            if (usNb > 0.08f) { float sc = sqrtf(0.08f / usNb); uxNb*=sc; uyNb*=sc; uzNb*=sc; usNb = 0.08f; }
                            for (int qi = 0; qi < Q; ++qi) {
                                if (c[qi][flowAxis] * flowSign >= 0) continue;
                                cfNextPtr[(size_t)qi * cTotal + cell] = equilibriumKernel(qi, 1.0f, uxNb, uyNb, uzNb, usNb);
                            }
                        }
                    }
                }
            }
        }
        cf.swap(cfNext);
    }

    // Вычитаем средний дрейф массы из грубого поля плотности и ограничиваем акустические волны до физического предела O(Ma^2)
    {
        double sumR = 0.0;
        int cntR = 0;
        for (int cc = 0; cc < cTotal; ++cc) {
            if (!cSolid[cc] && std::isfinite(cRho[cc])) { sumR += cRho[cc]; cntR++; }
        }
        float meanShift = (cntR > 0) ? (float)(sumR / (double)cntR - 1.0) : 0.0f;
        const float maxDRho = std::min(0.012f, 1.5f * U0mag * U0mag * 3.0f);
        for (int cc = 0; cc < cTotal; ++cc) {
            if (!cSolid[cc]) {
                cRho[cc] = 1.0f + glm::clamp(cRho[cc] - meanShift - 1.0f, -maxDRho, maxDRho);
            }
        }
    }

    // Трилинейная пролонгация (rho, ux, uy, uz) на основную сетку
    float* __restrict fPtr = f.data();
    const char* __restrict solidPtr = lbmIsSolid.data();
    const char* __restrict groundPtr = lbmIsGround.data();
    float velScale = sanitizeVelScale(flowSpeed, U0mag);
    const float pFactor = cs2 * velScale * velScale * airDensity;

    #ifdef _OPENMP
    #pragma omp parallel for schedule(static)
    #endif
    for (int z = 0; z < lbmNz; ++z) {
        float fz = ((float)z + 0.5f) / szScale - 0.5f;
        int iz = glm::clamp((int)std::floor(fz), 0, cNz - 2);
        float tz = glm::clamp(fz - (float)iz, 0.0f, 1.0f);
        for (int y = 0; y < lbmNy; ++y) {
            float fy = ((float)y + 0.5f) / syScale - 0.5f;
            int iy = glm::clamp((int)std::floor(fy), 0, cNy - 2);
            float ty = glm::clamp(fy - (float)iy, 0.0f, 1.0f);
            for (int x = 0; x < lbmNx; ++x) {
                const int cell = (z * lbmNy + y) * lbmNx + x;
                if (solidPtr[cell] || groundPtr[cell]) {
                    lbmRho[cell] = 1.0f;
                    lbmUx[cell] = lbmUy[cell] = lbmUz[cell] = 0.0f;
                    lbmUxWorld[cell] = lbmUyWorld[cell] = lbmUzWorld[cell] = 0.0f;
                    lbmPressure[cell] = 0.0f;
                    for (int qi = 0; qi < Q; ++qi)
                        fPtr[(size_t)qi * total + cell] = equilibriumKernel(qi, 1.0f, 0.0f, 0.0f, 0.0f, 0.0f);
                    continue;
                }
                float fx = ((float)x + 0.5f) / sxScale - 0.5f;
                int ix = glm::clamp((int)std::floor(fx), 0, cNx - 2);
                float tx = glm::clamp(fx - (float)ix, 0.0f, 1.0f);

                float rhoAcc = 0.0f, uxAcc = 0.0f, uyAcc = 0.0f, uzAcc = 0.0f, wSum = 0.0f;
                for (int dz = 0; dz <= 1; ++dz)
                    for (int dy = 0; dy <= 1; ++dy)
                        for (int dx = 0; dx <= 1; ++dx) {
                            int cc = ((iz + dz) * cNy + (iy + dy)) * cNx + (ix + dx);
                            if (cSolid[cc]) continue;
                            float ww = (dx ? tx : 1.0f - tx) * (dy ? ty : 1.0f - ty) * (dz ? tz : 1.0f - tz);
                            rhoAcc += cRho[cc] * ww;
                            uxAcc += cUx[cc] * ww;
                            uyAcc += cUy[cc] * ww;
                            uzAcc += cUz[cc] * ww;
                            wSum += ww;
                        }
                float rho = (wSum > 1e-5f) ? (rhoAcc / wSum) : 1.0f;
                float ux  = (wSum > 1e-5f) ? (uxAcc / wSum)  : inUx;
                float uy  = (wSum > 1e-5f) ? (uyAcc / wSum)  : inUy;
                float uz  = (wSum > 1e-5f) ? (uzAcc / wSum)  : inUz;
                if (!std::isfinite(rho) || rho < 0.7f || rho > 1.3f) rho = 1.0f;
                float usqr = ux*ux + uy*uy + uz*uz;
                const float uCap = std::min(0.06f, 2.25f * U0mag * U0mag);
                if (!std::isfinite(usqr) || usqr > uCap) {
                    float sc = (usqr > 1e-9f && std::isfinite(usqr)) ? sqrtf(uCap / usqr) : 0.0f;
                    ux *= sc; uy *= sc; uz *= sc;
                    usqr = ux*ux + uy*uy + uz*uz;
                }
                lbmRho[cell] = rho;
                lbmUx[cell] = ux; lbmUy[cell] = uy; lbmUz[cell] = uz;
                lbmUxWorld[cell] = ux * velScale;
                lbmUyWorld[cell] = uy * velScale;
                lbmUzWorld[cell] = uz * velScale;
                lbmPressure[cell] = (rho - 1.0f) * pFactor;
                for (int qi = 0; qi < Q; ++qi)
                    fPtr[(size_t)qi * total + cell] = equilibriumKernel(qi, rho, ux, uy, uz, usqr);
            }
        }
    }

    s_didWarmup = true;
    computeLBMVorticityAndQ();
    auto wt1 = std::chrono::high_resolution_clock::now();
    float warmMs = std::chrono::duration<float, std::milli>(wt1 - wt0).count();
    DBG_PHYS("LBM: прогрев %d шагов на грубой сетке %dx%dx%d завершён за %.1f мс",
             coarseSteps, cNx, cNy, cNz, warmMs);
}

void lbmActivateWithPrecompute(int preSteps) {
    lbmParams.enabled = true;
    if (!lbmInitialized) {
        initLBM();
    }
    if (!lbmInitialized) return;
    if (preSteps > 0) {
        const long long total = (long long)lbmNx * (long long)lbmNy * (long long)lbmNz;
        const int maxBudget = (total > 500000) ? 4 : ((total > 180000) ? 8 : 14);
        const int stepsToRun = std::max(1, std::min(preSteps, maxBudget));
        stepLBMCPUEx(stepsToRun, true);
        computeLBMVorticityAndQ();
    }
}

void resetLBM() {
    std::cout << "[LBM] Reset..." << std::endl;
    DBG_PHYS("LBM: сброс решателя");
    debugLogAction("сброс LBM", "сетка %dx%dx%d", lbmNx, lbmNy, lbmNz);
    shutdownLBM();
    initLBM();
}

void shutdownLBM() {
    lbmStopAsyncWorker();
    cudaLbmShutdown();
    s_gpuLbmActive = false;
    s_cachedCVValid = false;
    s_cachedCVForceN = glm::vec3(0.0f);
    s_memValid = false;
    s_memForceLB = glm::vec3(0.0f);
    s_memMomentLB = glm::vec3(0.0f);
    s_movingBodyActive = false;
    if (lbmInitialized) DBG_PHYS("LBM: остановлен на шаге %d", lbmCurrentStep);
    thermalShutdown();
    auto releaseVec = [](auto& v) {
        using V = std::decay_t<decltype(v)>;
        V().swap(v);
    };
    releaseVec(s_prevSolidTmp);
    releaseVec(s_tileMem);
    releaseVec(f);
    releaseVec(fNext);
    releaseVec(lbmRho);
    releaseVec(lbmUx);
    releaseVec(lbmUy);
    releaseVec(lbmUz);
    releaseVec(lbmUxWorld);
    releaseVec(lbmUyWorld);
    releaseVec(lbmUzWorld);
    releaseVec(lbmVorticityMag);
    releaseVec(lbmQCriterion);
    releaseVec(lbmPressure);
    releaseVec(lbmTKEField);
    releaseVec(lbmStrainMag);
    releaseVec(lbmIsSolid);
    releaseVec(lbmIsGround);
    releaseVec(lbmWallDist);
    releaseVec(s_nuT);
    releaseVec(s_lbmSDF);
    releaseVec(s_tiles);
    s_workerState = LBMFieldState{};
    {
        std::lock_guard<std::mutex> lk(s_snapMtx);
        s_readySnap = LBMFieldState{};
    }
    lbmNx = lbmNy = lbmNz = 0;
    lbmInitialized = false;
    sHasBody = false;
    lbmCurrentStep = 0;
    lbmConverged = false;
}

void stepLBMCPU(int steps) {
    stepLBMCPUEx(steps, true);
}

void stepLBMCPUEx(int steps, bool updateWorldFields) {
    stepLBMCPUImpl(steps, updateWorldFields, nullptr);
}

static void stepLBMCPUImpl(int steps, bool updateWorldFields, LBMFieldState* st) {
    if (!lbmInitialized) return;
    if (lbmNx <= 0 || lbmNy <= 0 || lbmNz <= 0) return;
    size_t totalSz = (size_t)lbmNx * (size_t)lbmNy * (size_t)lbmNz;
    if (totalSz == 0 || totalSz > 20*1024*1024) return;
    int total = (int)totalSz;
    std::vector<float>& rhoVec   = st ? st->rho      : lbmRho;
    std::vector<float>& uxVec    = st ? st->ux       : lbmUx;
    std::vector<float>& uyVec    = st ? st->uy       : lbmUy;
    std::vector<float>& uzVec    = st ? st->uz       : lbmUz;
    std::vector<float>& uxWVec   = st ? st->uxW      : lbmUxWorld;
    std::vector<float>& uyWVec   = st ? st->uyW      : lbmUyWorld;
    std::vector<float>& uzWVec   = st ? st->uzW      : lbmUzWorld;
    std::vector<float>& pressVec = st ? st->pressure : lbmPressure;
    std::vector<float>& tkeVec   = st ? st->tkeField : lbmTKEField;
    std::vector<float>& strVec   = st ? st->strain   : lbmStrainMag;

    int&       curStepRef    = st ? st->step          : lbmCurrentStep;
    float&     avgRhoRef     = st ? st->avgRho        : lbmAvgRho;
    float&     avgKERef      = st ? st->avgKE         : lbmAvgKineticEnergy;
    float&     maxVelLBRef   = st ? st->maxVelLB      : lbmMaxVelocityLB;
    float&     maxVelWRef    = st ? st->maxVelWorld   : lbmMaxVelocityWorld;
    float&     tkeScalarRef  = st ? st->tke           : lbmTKE;
    float&     convRef       = st ? st->convergence   : lbmConvergence;
    bool&      convergedRef  = st ? st->converged     : lbmConverged;
    float&     pMinRef       = st ? st->pMin          : lbmPressureMin;
    float&     pMaxRef       = st ? st->pMax          : lbmPressureMax;
    float&     resRhoRef     = st ? st->resRho        : lbmResidualRho;
    float&     resURef       = st ? st->resU          : lbmResidualU;
    float&     timeMsRef     = st ? st->timeMs        : lbmTimeMs;
    float&     maxNuTRef     = st ? st->maxNuTRatio   : s_maxNuTRatio;
    float&     lastEnstRef   = st ? st->lastEnstrophy : s_lastEnstrophy;
    float&     lastResURef   = st ? st->lastResidualU : s_lastResidualU;
    long long& negPopsRef    = st ? st->negPops       : lbmNegativePops;
    long long& badPopsRef    = st ? st->badPops       : lbmBadPops;
    long long& rhoOutRef     = st ? st->rhoOut        : lbmRhoOutOfRange;
    long long& rhoNanRef     = st ? st->rhoNan        : lbmRhoNonFinite;
    long long& uLimRef       = st ? st->uLim          : lbmULimited;
    long long& pNanRef       = st ? st->pNan          : lbmPressureNonFinite;

    if (total != (int)rhoVec.size()) return;
    if (f.size() != totalSz * (size_t)Q) return;
    if ((int)s_nuT.size() != total) s_nuT.assign(total, 0.0f);

    auto t0 = std::chrono::high_resolution_clock::now();

    float tau0 = lbmParams.tau;
    if (!std::isfinite(tau0) || tau0 < 0.501f) tau0 = 0.55f;
    if (tau0 > 1.5f) tau0 = 1.5f;
    const float nu0 = (tau0 - 0.5f) * cs2;
    float inUx, inUy, inUz;
    computeInletVelocityLB(inUx, inUy, inUz);
    float U0mag = std::sqrt(inUx*inUx + inUy*inUy + inUz*inUz);
    if (!std::isfinite(U0mag) || U0mag < 1e-6f) U0mag = 0.08f;

    int flowAxis, flowSign;
    glm::vec3 flowDir;
    computeFlowAxis(flowAxis, flowSign, flowDir);

    if (s_tiles.empty() ||
        s_tileSpongeCfg != lbmParams.spongeLayers ||
        s_tileFlagshipCfg != lbmParams.useFlagshipBoundaries ||
        s_tileConvOutletCfg != lbmParams.useConvectiveOutlet ||
        s_tilePeriodicXCfg != lbmParams.periodicX ||
        s_tilePeriodicZCfg != lbmParams.periodicZ ||
        s_tileAxisCfg != flowAxis ||
        s_tileSignCfg != flowSign) {
        rebuildLBMTiles();
    }

    float velScale = sanitizeVelScale(flowSpeed, U0mag);

    // CUDA D3Q19 ускорение при useGPU == true (включая GPU 6-DoF moving-body BFL + GPU MEM 48B + async DMA)
    const bool canGpuMoving = !s_movingBodyActive || (!g_distanceField.empty() && g_voxNx > 0 && g_voxNy > 0 && g_voxNz > 0);
    if (st == nullptr && lbmParams.useGPU && !thermalParams.enabled && canGpuMoving && steps > 0) {
        if (!s_gpuLbmActive && cudaLbmAvailable()) {
            std::vector<unsigned char> solidMask(totalSz, 0);
            for (size_t i = 0; i < totalSz; ++i) {
                solidMask[i] = (unsigned char)((lbmIsSolid[i] ? 1u : 0u) | (lbmIsGround[i] ? 2u : 0u));
            }
            CudaLbmConfig cfgInit = makeCudaLbmConfig(tau0, inUx, inUy, inUz, flowAxis, flowSign, velScale, 1.0f, true);
            s_gpuLbmActive = (cudaLbmInit(solidMask.data(), f.data(), &cfgInit) != 0);
        }
        if (s_gpuLbmActive) {
            const float massErr = 1.0f - (std::isfinite(lbmAvgRho) ? lbmAvgRho : 1.0f);
            s_syncMassIntegral = glm::clamp(s_syncMassIntegral + massErr, -50.0f, 50.0f);
            const float rhoOutPI = glm::clamp(1.0f + 0.15f * massErr + 0.001f * s_syncMassIntegral, 0.94f, 1.06f);
            double memFM[6] = { 0.0, 0.0, 0.0, 0.0, 0.0, 0.0 };
            int memValidFlag = 0;
            int fieldsUpdatedFlag = 0;
            CudaLbmConfig cfg = makeCudaLbmConfig(tau0, inUx, inUy, inUz, flowAxis, flowSign, velScale, rhoOutPI, false);
            if (steps > 8) cfg.asyncFieldDownload = 0; // batch/precompute: drain snapshot synchronously
            cfg.computeMem = 1;
            cfg.outMemForceMoment = memFM;
            cfg.outMemValid = &memValidFlag;
            cfg.outFieldsUpdated = &fieldsUpdatedFlag;
            if (cudaLbmStep(steps, &cfg, lbmRho.data(), lbmUx.data(), lbmUy.data(), lbmUz.data())) {
                if (memValidFlag) {
                    const glm::vec3 mf((float)memFM[0], (float)memFM[1], (float)memFM[2]);
                    const glm::vec3 mm((float)memFM[3], (float)memFM[4], (float)memFM[5]);
                    if (std::isfinite(mf.x) && std::isfinite(mf.y) && std::isfinite(mf.z) &&
                        std::isfinite(mm.x) && std::isfinite(mm.y) && std::isfinite(mm.z)) {
                        s_memForceLB = mf;
                        s_memMomentLB = mm;
                        s_memValid = true;
                    }
                }
                if (fieldsUpdatedFlag) {
                    const float rhoPhys = (std::isfinite(airDensity) && airDensity > 0.01f) ? airDensity : 1.225f;
                    const float pFactor = rhoPhys * cs2 * velScale * velScale;
                    double sumRho = 0.0, sumKE = 0.0;
                    float maxVelLB = 0.0f, pMin = 1e30f, pMax = -1e30f;
                    long long fluidCnt = 0;
                    for (int i = 0; i < total; ++i) {
                        if (lbmIsSolid[i] || lbmIsGround[i]) {
                            lbmUxWorld[i] = lbmUyWorld[i] = lbmUzWorld[i] = 0.0f;
                            lbmPressure[i] = 0.0f;
                            continue;
                        }
                        const float ux = lbmUx[i], uy = lbmUy[i], uz = lbmUz[i], r = lbmRho[i];
                        lbmUxWorld[i] = ux * velScale;
                        lbmUyWorld[i] = uy * velScale;
                        lbmUzWorld[i] = uz * velScale;
                        const float p = (r - 1.0f) * pFactor;
                        lbmPressure[i] = p;
                        if (p < pMin) pMin = p;
                        if (p > pMax) pMax = p;
                        const float u2 = ux * ux + uy * uy + uz * uz;
                        const float um = std::sqrt(u2);
                        if (um > maxVelLB) maxVelLB = um;
                        sumRho += (double)r;
                        sumKE += 0.5 * (double)u2;
                        fluidCnt++;
                    }
                    lbmAvgRho = (fluidCnt > 0) ? (float)(sumRho / (double)fluidCnt) : 1.0f;
                    lbmAvgKineticEnergy = (fluidCnt > 0) ? (float)(sumKE / (double)fluidCnt) : 0.0f;
                    lbmMaxVelocityLB = maxVelLB;
                    lbmMaxVelocityWorld = maxVelLB * velScale;
                    if (fluidCnt > 0) { lbmPressureMin = pMin; lbmPressureMax = pMax; }
                    s_cachedCVValid = false;
                }
                lbmCurrentStep += steps;
                auto tGpuEnd = std::chrono::high_resolution_clock::now();
                lbmTimeMs = std::chrono::duration<float, std::milli>(tGpuEnd - t0).count();
                return;
            }
            char cErr[512] = {0};
            if (cudaConsumeError(cErr, sizeof(cErr)))
                DBG_PHYS("LBM CUDA step fallback -> CPU: %s", cErr);
            s_gpuLbmActive = false;
        }
    }
    const float velScale2 = velScale * velScale;

    float* __restrict fPtr = f.data();
    float* __restrict fNextPtr = fNext.data();
    float* __restrict rhoPtr = rhoVec.data();
    float* __restrict uxPtr = uxVec.data();
    float* __restrict uyPtr = uyVec.data();
    float* __restrict uzPtr = uzVec.data();
    float* __restrict tkePtr = tkeVec.data();
    float* __restrict strainPtr = strVec.data();
    float* __restrict nuTPtr = s_nuT.data();
    const char* __restrict solidPtr = lbmIsSolid.data();
    const char* __restrict groundPtr = lbmIsGround.data();
    const unsigned char* __restrict wallDistPtr = lbmWallDist.data();
    const float* __restrict sdfPtr = s_lbmSDF.data();

    const int Nx = lbmNx, Ny = lbmNy, Nz = lbmNz;
    const int strideY = Nx;
    const int strideZ = Nx*Ny;
    const int numTiles = (int)s_tiles.size();
    const LBMCollisionMode colMode = lbmEffectiveCollisionMode();
    const LBMTurbulenceModel turbMode = lbmEffectiveTurbulenceModel();
    const bool flagshipBC = lbmParams.useFlagshipBoundaries;
    const bool useBFL = lbmParams.useCurvedBoundary && ((int)s_lbmSDF.size() == total);
    const int axisLen = (flowAxis == 0) ? Nx : ((flowAxis == 1) ? Ny : Nz);
    const int spongeN = !lbmParams.periodicX
                      ? (flagshipBC
                         ? std::max(0, std::min(lbmParams.spongeLayers, axisLen / 3))
                         : (lbmParams.useConvectiveOutlet ? std::max(0, std::min(4, axisLen / 4)) : 0))
                      : 0;
    const float spongeStr = flagshipBC
                          ? std::max(0.0f, std::min(lbmParams.spongeStrength, 2.0f))
                          : 0.45f;
    const float CsCfg = glm::clamp(std::isfinite(lbmParams.smagorinskyC) ? lbmParams.smagorinskyC : 0.12f, 0.0f, 0.3f);
    const float CwCfg = glm::clamp(std::isfinite(lbmParams.waleC) ? lbmParams.waleC : 0.325f, 0.0f, 0.6f);

    const float rhoPhysWM = (std::isfinite(airDensity) && airDensity > 0.01f) ? airDensity : 1.225f;
    const float muPhysWM = airSutherlandViscosity(airTemperature);
    const float nuPhysWM = muPhysWM / rhoPhysWM;
    const float dxPhysWM = std::max(1e-6f, (lbmCellSizeX + lbmCellSizeY + lbmCellSizeZ) / 3.0f);
    const bool useWallModel = (turbMode != LBMTurbulenceModel::None) && lbmParams.useWallModel && (lbmReynolds > 1.0e4f);
    const float invVelScale2 = 1.0f / std::max(1e-6f, velScale2);

    const glm::vec3 comWorldEff = s_movingBodyActive ? s_movingComWorld : center;
    const double comCellX = std::isfinite(comWorldEff.x)
                          ? ((double)(comWorldEff.x - lbmMinX) / (double)std::max(1e-6f, lbmCellSizeX))
                          : (0.5 * (double)Nx);
    const double comCellY = std::isfinite(comWorldEff.y)
                          ? ((double)(comWorldEff.y - lbmMinY) / (double)std::max(1e-6f, lbmCellSizeY))
                          : (0.5 * (double)Ny);
    const double comCellZ = std::isfinite(comWorldEff.z)
                          ? ((double)(comWorldEff.z - lbmMinZ) / (double)std::max(1e-6f, lbmCellSizeZ))
                          : (0.5 * (double)Nz);
    const bool movingBody = s_movingBodyActive;
    const glm::vec3 mLinLB = s_movingLinVelLB;
    const glm::vec3 mAngLB = s_movingAngVelLB;
    if ((int)s_tileMem.size() != numTiles) s_tileMem.assign((size_t)numTiles, TileMemAccum{});

    // Таблицы зеркального отражения по одной оси (для свободного скольжения на боковых стенках)
    static const int reflX[19] = { 0, 2,1, 3,4, 5,6, 10,9,8,7, 14,13,12,11, 15,16,17,18 };
    static const int reflY[19] = { 0, 1,2, 4,3, 5,6, 9,10,7,8, 11,12,13,14, 18,17,16,15 };
    static const int reflZ[19] = { 0, 1,2, 3,4, 6,5, 7,8,9,10, 13,14,11,12, 17,18,15,16 };

    int offQ[19];
    for (int qi = 0; qi < Q; ++qi)
        offQ[qi] = -(c[qi][2]*Ny*Nx) - c[qi][1]*Nx - c[qi][0];

    static float s_syncPrevKinetic = 0.0f;
    float& prevKinetic = st ? st->prevKinetic : s_syncPrevKinetic;
    float& massIntRef = st ? st->massIntegral : s_syncMassIntegral;
    bool hasDiverged = false;

    for (int s = 0; s < steps; ++s) {
        float stepInUx = inUx, stepInUy = inUy, stepInUz = inUz;
        if (!s_didWarmup && lbmParams.rampSteps > 0 && !lbmParams.periodicX &&
            curStepRef < lbmParams.rampSteps) {
            const float tRamp = (float)(curStepRef + 1) / (float)lbmParams.rampSteps;
            const float rampFactor = 0.15f + 0.85f * 0.5f * (1.0f - cosf(3.14159265f * tRamp));
            stepInUx *= rampFactor;
            stepInUy *= rampFactor;
            stepInUz *= rampFactor;
        }
        float maxVelGlobal = 0.0f;
        float maxNuTLocal = 0.0f;
        double avgRhoAcc = 0.0;
        double kineticAcc = 0.0;
        double tkeAcc = 0.0;
        double enstrophyAcc = 0.0;
        int nanCount = 0;
        long long negPops = 0;
        long long badPops = 0;
        long long rhoOut = 0, rhoNonFin = 0, uLim = 0;

        // 1) Предварительный проход градиентов скорости: WALE / Smagorinsky + Enstrophy
        // Читает только lbmUx/Uy/Uz предыдущего шага -> детерминирован при любом числе потоков!
        if (turbMode != LBMTurbulenceModel::None) {
            #ifdef _OPENMP
            #pragma omp parallel reduction(+:enstrophyAcc)
            {
            float tMaxNuT = 0.0f;
            #pragma omp for schedule(dynamic, 4) nowait
            #else
            float tMaxNuT = 0.0f;
            #endif
            for (int ti = 0; ti < numTiles; ++ti) {
                const LBMTile& tile = s_tiles[ti];
                if (tile.kind == TILE_ALL_SOLID) continue;

                if (tile.kind == TILE_FLUID_INTERIOR) {
                    for (int z = tile.z0; z < tile.z1; ++z) {
                        for (int y = tile.y0; y < tile.y1; ++y) {
                            const int rowBase = (z*Ny + y)*Nx;
                            for (int x = tile.x0; x < tile.x1; ++x) {
                                const int cell = rowBase + x;
                                const int xm = cell - 1, xp = cell + 1;
                                const int ym = cell - strideY, yp = cell + strideY;
                                const int zm = cell - strideZ, zp = cell + strideZ;

                                const float dux_dx = (uxPtr[xp] - uxPtr[xm]) * 0.5f;
                                const float duy_dy = (uyPtr[yp] - uyPtr[ym]) * 0.5f;
                                const float duz_dz = (uzPtr[zp] - uzPtr[zm]) * 0.5f;
                                const float dux_dy = (uxPtr[yp] - uxPtr[ym]) * 0.5f;
                                const float dux_dz = (uxPtr[zp] - uxPtr[zm]) * 0.5f;
                                const float duy_dx = (uyPtr[xp] - uyPtr[xm]) * 0.5f;
                                const float duy_dz = (uyPtr[zp] - uyPtr[zm]) * 0.5f;
                                const float duz_dx = (uzPtr[xp] - uzPtr[xm]) * 0.5f;
                                const float duz_dy = (uzPtr[yp] - uzPtr[ym]) * 0.5f;

                                const float wx = duz_dy - duy_dz;
                                const float wy = dux_dz - duz_dx;
                                const float wz = duy_dx - dux_dy;
                                enstrophyAcc += (double)(wx*wx + wy*wy + wz*wz);

                                const float Sxx = dux_dx, Syy = duy_dy, Szz = duz_dz;
                                const float Sxy = 0.5f*(dux_dy + duy_dx);
                                const float Sxz = 0.5f*(dux_dz + duz_dx);
                                const float Syz = 0.5f*(duy_dz + duz_dy);
                                const float S2 = Sxx*Sxx + Syy*Syy + Szz*Szz + 2.0f*(Sxy*Sxy + Sxz*Sxz + Syz*Syz);
                                const float sMag = std::sqrt(2.0f * S2);
                                strainPtr[cell] = sMag;

                                float nut = 0.0f;
                                if (turbMode == LBMTurbulenceModel::WALE) {
                                    const float gxx2 = dux_dx*dux_dx + dux_dy*duy_dx + dux_dz*duz_dx;
                                    const float gyy2 = duy_dx*dux_dy + duy_dy*duy_dy + duy_dz*duz_dy;
                                    const float gzz2 = duz_dx*dux_dz + duz_dy*duy_dz + duz_dz*duz_dz;
                                    const float gxy2 = dux_dx*dux_dy + dux_dy*duy_dy + dux_dz*duz_dy;
                                    const float gyx2 = duy_dx*dux_dx + duy_dy*duy_dx + duy_dz*duz_dx;
                                    const float gxz2 = dux_dx*dux_dz + dux_dy*duy_dz + dux_dz*duz_dz;
                                    const float gzx2 = duz_dx*dux_dx + duz_dy*duy_dx + duz_dz*duz_dx;
                                    const float gyz2 = duy_dx*dux_dz + duy_dy*duy_dz + duy_dz*duz_dz;
                                    const float gzy2 = duz_dx*dux_dy + duz_dy*duy_dy + duz_dz*duz_dy;
                                    const float tr3 = (gxx2 + gyy2 + gzz2) * (1.0f / 3.0f);
                                    const float Sdxx = gxx2 - tr3, Sdyy = gyy2 - tr3, Sdzz = gzz2 - tr3;
                                    const float Sdxy = 0.5f*(gxy2 + gyx2);
                                    const float Sdxz = 0.5f*(gxz2 + gzx2);
                                    const float Sdyz = 0.5f*(gyz2 + gzy2);
                                    const float Sd2 = Sdxx*Sdxx + Sdyy*Sdyy + Sdzz*Sdzz + 2.0f*(Sdxy*Sdxy + Sdxz*Sdxz + Sdyz*Sdyz);
                                    if (Sd2 > 1e-18f) {
                                        const float sqrtSd2 = std::sqrt(Sd2);
                                        const float num = Sd2 * sqrtSd2;
                                        const float den = (S2 * S2 * std::sqrt(S2)) + (Sd2 * std::sqrt(sqrtSd2)) + 1e-24f;
                                        nut = (CwCfg * CwCfg) * (num / den);
                                    }
                                } else {
                                    float Cs = CsCfg;
                                    const int wd = lbmWallDist.empty() ? 6 : (int)wallDistPtr[cell];
                                    if (wd <= 5) Cs *= kVanDriest[wd];
                                    nut = Cs * Cs * sMag;
                                }
                                if (!std::isfinite(nut) || nut < 0.0f) nut = 0.0f;
                                if (nut > 0.35f) nut = 0.35f;
                                nuTPtr[cell] = nut;
                                if (nut > tMaxNuT) tMaxNuT = nut;
                            }
                        }
                    }
                } else {
                    for (int z = tile.z0; z < tile.z1; ++z) {
                        for (int y = tile.y0; y < tile.y1; ++y) {
                            const int rowBase = (z*Ny + y)*Nx;
                            for (int x = tile.x0; x < tile.x1; ++x) {
                                const int cell = rowBase + x;
                                if (solidPtr[cell] || groundPtr[cell]) {
                                    strainPtr[cell] = 0.0f; nuTPtr[cell] = 0.0f; continue;
                                }
                                bool lesInlet = false, lesOutlet = false;
                                if (flowAxis == 0) {
                                    lesInlet  = (flowSign > 0) ? (x == 0)     : (x == Nx-1);
                                    lesOutlet = (flowSign > 0) ? (x == Nx-1)  : (x == 0);
                                } else if (flowAxis == 1) {
                                    lesInlet  = (flowSign > 0) ? (y == 0)     : (y == Ny-1);
                                    lesOutlet = (flowSign > 0) ? (y == Ny-1)  : (y == 0);
                                } else {
                                    lesInlet  = (flowSign > 0) ? (z == 0)     : (z == Nz-1);
                                    lesOutlet = (flowSign > 0) ? (z == Nz-1)  : (z == 0);
                                }
                                if (lesInlet || lesOutlet ||
                                    !(x > 0 && x < Nx-1 && y > 0 && y < Ny-1 && z > 0 && z < Nz-1)) {
                                    strainPtr[cell] = 0.0f; nuTPtr[cell] = 0.0f; continue;
                                }
                                const int xm = cell - 1, xp = cell + 1;
                                const int ym = cell - strideY, yp = cell + strideY;
                                const int zm = cell - strideZ, zp = cell + strideZ;
                                if (solidPtr[xm] || solidPtr[xp] || solidPtr[ym] ||
                                    solidPtr[yp] || solidPtr[zm] || solidPtr[zp] ||
                                    groundPtr[xm] || groundPtr[xp] || groundPtr[ym] ||
                                    groundPtr[yp] || groundPtr[zm] || groundPtr[zp]) {
                                    if (useWallModel) {
                                        const float u1LB = std::sqrt(uxPtr[cell]*uxPtr[cell] + uyPtr[cell]*uyPtr[cell] + uzPtr[cell]*uzPtr[cell]);
                                        const float u1Phys = u1LB * velScale;
                                        const float nuOverDy = nuPhysWM / dxPhysWM;
                                        // Werner-Wengle (1993): A = 8.3, B = 1/7
                                        constexpr float kWWUcFactor = 139.607f; // 8.3^(7/3)
                                        const float uc = 0.5f * nuOverDy * kWWUcFactor;
                                        float nutWW = 0.0f;
                                        const float y1LB = 0.5f;
                                        strainPtr[cell] = u1LB / y1LB;
                                        if (u1Phys > uc && u1LB > 1e-6f) {
                                            constexpr float kWWC1 = 7.23568f;   // (3/7)*8.3^(4/3)
                                            constexpr float kWWC2 = 0.137694f;  // (8/7)/8.3
                                            const float t1 = kWWC1 * std::pow(nuOverDy, 8.0f / 7.0f);
                                            const float t2 = kWWC2 * std::pow(nuOverDy, 1.0f / 7.0f) * u1Phys;
                                            const float tauWallOverRho = std::pow(t1 + t2, 1.75f);
                                            const float nuEffLB = (tauWallOverRho * invVelScale2) * (y1LB / u1LB);
                                            nutWW = std::max(0.0f, nuEffLB - nu0);
                                            if (!std::isfinite(nutWW)) nutWW = 0.0f;
                                            if (nutWW > 0.35f) nutWW = 0.35f;
                                        }
                                        nuTPtr[cell] = nutWW;
                                        if (nutWW > tMaxNuT) tMaxNuT = nutWW;
                                    } else {
                                        strainPtr[cell] = 0.0f; nuTPtr[cell] = 0.0f;
                                    }
                                    continue;
                                }
                                const float dux_dx = (uxPtr[xp] - uxPtr[xm]) * 0.5f;
                                const float duy_dy = (uyPtr[yp] - uyPtr[ym]) * 0.5f;
                                const float duz_dz = (uzPtr[zp] - uzPtr[zm]) * 0.5f;
                                const float dux_dy = (uxPtr[yp] - uxPtr[ym]) * 0.5f;
                                const float dux_dz = (uxPtr[zp] - uxPtr[zm]) * 0.5f;
                                const float duy_dx = (uyPtr[xp] - uyPtr[xm]) * 0.5f;
                                const float duy_dz = (uyPtr[zp] - uyPtr[zm]) * 0.5f;
                                const float duz_dx = (uzPtr[xp] - uzPtr[xm]) * 0.5f;
                                const float duz_dy = (uzPtr[yp] - uzPtr[ym]) * 0.5f;

                                const float wx = duz_dy - duy_dz;
                                const float wy = dux_dz - duz_dx;
                                const float wz = duy_dx - dux_dy;
                                enstrophyAcc += (double)(wx*wx + wy*wy + wz*wz);

                                const float Sxx = dux_dx, Syy = duy_dy, Szz = duz_dz;
                                const float Sxy = 0.5f*(dux_dy + duy_dx);
                                const float Sxz = 0.5f*(dux_dz + duz_dx);
                                const float Syz = 0.5f*(duy_dz + duz_dy);
                                const float S2 = Sxx*Sxx + Syy*Syy + Szz*Szz + 2.0f*(Sxy*Sxy + Sxz*Sxz + Syz*Syz);
                                const float sMag = std::sqrt(2.0f * S2);
                                strainPtr[cell] = sMag;

                                float nut = 0.0f;
                                if (turbMode == LBMTurbulenceModel::WALE) {
                                    const float gxx2 = dux_dx*dux_dx + dux_dy*duy_dx + dux_dz*duz_dx;
                                    const float gyy2 = duy_dx*dux_dy + duy_dy*duy_dy + duy_dz*duz_dy;
                                    const float gzz2 = duz_dx*dux_dz + duz_dy*duy_dz + duz_dz*duz_dz;
                                    const float gxy2 = dux_dx*dux_dy + dux_dy*duy_dy + dux_dz*duz_dy;
                                    const float gyx2 = duy_dx*dux_dx + duy_dy*duy_dx + duy_dz*duz_dx;
                                    const float gxz2 = dux_dx*dux_dz + dux_dy*duy_dz + dux_dz*duz_dz;
                                    const float gzx2 = duz_dx*dux_dx + duz_dy*duy_dx + duz_dz*duz_dx;
                                    const float gyz2 = duy_dx*dux_dz + duy_dy*duy_dz + duy_dz*duz_dz;
                                    const float gzy2 = duz_dx*dux_dy + duz_dy*duy_dy + duz_dz*duz_dy;
                                    const float tr3 = (gxx2 + gyy2 + gzz2) * (1.0f / 3.0f);
                                    const float Sdxx = gxx2 - tr3, Sdyy = gyy2 - tr3, Sdzz = gzz2 - tr3;
                                    const float Sdxy = 0.5f*(gxy2 + gyx2);
                                    const float Sdxz = 0.5f*(gxz2 + gzx2);
                                    const float Sdyz = 0.5f*(gyz2 + gzy2);
                                    const float Sd2 = Sdxx*Sdxx + Sdyy*Sdyy + Sdzz*Sdzz + 2.0f*(Sdxy*Sdxy + Sdxz*Sdxz + Sdyz*Sdyz);
                                    if (Sd2 > 1e-18f) {
                                        const float sqrtSd2 = std::sqrt(Sd2);
                                        const float num = Sd2 * sqrtSd2;
                                        const float den = (S2 * S2 * std::sqrt(S2)) + (Sd2 * std::sqrt(sqrtSd2)) + 1e-24f;
                                        nut = (CwCfg * CwCfg) * (num / den);
                                    }
                                } else {
                                    float Cs = CsCfg;
                                    const int wd = lbmWallDist.empty() ? 6 : (int)wallDistPtr[cell];
                                    if (wd <= 5) Cs *= kVanDriest[wd];
                                    nut = Cs * Cs * sMag;
                                }
                                if (!std::isfinite(nut) || nut < 0.0f) nut = 0.0f;
                                if (nut > 0.35f) nut = 0.35f;
                                nuTPtr[cell] = nut;
                                if (nut > tMaxNuT) tMaxNuT = nut;
                            }
                        }
                    }
                }
            }
            #ifdef _OPENMP
            #pragma omp critical
            {
                if (tMaxNuT > maxNuTLocal) maxNuTLocal = tMaxNuT;
            }
            }
            #else
            if (tMaxNuT > maxNuTLocal) maxNuTLocal = tMaxNuT;
            #endif
        } else {
            #ifdef _OPENMP
            #pragma omp parallel for schedule(static)
            #endif
            for (int cell = 0; cell < total; ++cell) {
                nuTPtr[cell] = 0.0f;
            }
        }

        // 2) Столкновение — кэш-блокированный проход по тайлам (SoA: f[q*total + cell])
        const bool hasBuoyancy = (thermalParams.enabled && !thermalBuoyancyY.empty());
        const bool hasExtForce = (lbmParams.bodyForceX != 0.0f || lbmParams.bodyForceY != 0.0f || lbmParams.bodyForceZ != 0.0f || hasBuoyancy);

        #ifdef _OPENMP
        #pragma omp parallel reduction(+:avgRhoAcc,kineticAcc,tkeAcc,nanCount,negPops,badPops,rhoOut,rhoNonFin,uLim)
        {
        float tMaxVel = 0.0f;
        #pragma omp for schedule(dynamic, 4) nowait
        #else
        float tMaxVel = 0.0f;
        #endif
        for (int ti = 0; ti < numTiles; ++ti) {
            const LBMTile& tile = s_tiles[ti];
            if (tile.kind == TILE_ALL_SOLID) {
                for (int z = tile.z0; z < tile.z1; ++z)
                    for (int y = tile.y0; y < tile.y1; ++y) {
                        const int rowBase = (z*Ny + y)*Nx;
                        for (int x = tile.x0; x < tile.x1; ++x) {
                            const int cell = rowBase + x;
                            rhoPtr[cell] = 1.0f;
                            uxPtr[cell] = 0.0f; uyPtr[cell] = 0.0f; uzPtr[cell] = 0.0f;
                            tkePtr[cell] = 0.0f; strainPtr[cell] = 0.0f;
                        }
                    }
                continue;
            }

            if (tile.kind == TILE_FLUID_INTERIOR) {
                for (int z = tile.z0; z < tile.z1; ++z) {
                    for (int y = tile.y0; y < tile.y1; ++y) {
                        const int rowBase = (z*Ny + y)*Nx;
                        for (int x = tile.x0; x < tile.x1; ++x) {
                            const int cell = rowBase + x;
                            float cellF[19];
                            for (int qi = 0; qi < Q; ++qi) {
                                cellF[qi] = fPtr[(size_t)qi * totalSz + (size_t)cell];
                            }

                            float rho = cellF[0] + cellF[1] + cellF[2] + cellF[3] + cellF[4] + cellF[5] + cellF[6]
                                      + cellF[7] + cellF[8] + cellF[9] + cellF[10] + cellF[11] + cellF[12]
                                      + cellF[13] + cellF[14] + cellF[15] + cellF[16] + cellF[17] + cellF[18];
                            if (!std::isfinite(rho) || rho < 0.5f || rho > 1.5f) {
                                for (int qi = 0; qi < Q; ++qi) {
                                    float fi = cellF[qi];
                                    if (!std::isfinite(fi)) { fi = w[qi]; nanCount++; badPops++; }
                                    if (fi < -1.0f || fi > 10.0f) { fi = w[qi]; badPops++; }
                                    cellF[qi] = fi;
                                }
                                rho = 0.0f;
                                for (int qi = 0; qi < Q; ++qi) rho += cellF[qi];
                                if (!std::isfinite(rho)) { rhoNonFin++; nanCount++; rho = 1.0f; }
                                else if (rho < 0.5f || rho > 1.5f) { rhoOut++; nanCount++; rho = 1.0f; }
                            }
                            const float invRho = 1.0f / rho;
                            float ux = ((cellF[1] + cellF[7] + cellF[9] + cellF[11] + cellF[13]) -
                                        (cellF[2] + cellF[8] + cellF[10] + cellF[12] + cellF[14])) * invRho;
                            float uy = ((cellF[3] + cellF[7] + cellF[10] + cellF[15] + cellF[17]) -
                                        (cellF[4] + cellF[8] + cellF[9] + cellF[16] + cellF[18])) * invRho;
                            float uz = ((cellF[5] + cellF[11] + cellF[14] + cellF[15] + cellF[18]) -
                                        (cellF[6] + cellF[12] + cellF[13] + cellF[16] + cellF[17])) * invRho;
                            if (!std::isfinite(ux) || !std::isfinite(uy) || !std::isfinite(uz)) { ux = 0; uy = 0; uz = 0; nanCount++; }

                            float usqr = ux*ux + uy*uy + uz*uz;
                            if (usqr > 0.09f) {
                                uLim++;
                                float sc = sqrtf(0.09f / usqr);
                                ux *= sc; uy *= sc; uz *= sc;
                                usqr = ux*ux + uy*uy + uz*uz;
                            }

                            float tauEff = tau0;
                            float strainMag = 0.0f;
                            if (turbMode != LBMTurbulenceModel::None) {
                                strainMag = strainPtr[cell];
                                const float nut = nuTPtr[cell];
                                if (nut > 0.0f) {
                                    tauEff = tau0 + nut * 3.0f;
                                    if (tauEff > 1.5f) tauEff = 1.5f;
                                }
                            } else {
                                strainPtr[cell] = 0.0f;
                            }
                            const float invTau = 1.0f / tauEff;

                            float Fx = lbmParams.bodyForceX;
                            float Fy = lbmParams.bodyForceY + (hasBuoyancy ? thermalBuoyancyY[cell] : 0.0f);
                            float Fz = lbmParams.bodyForceZ;
                            const bool hasForce = hasExtForce && (Fx != 0.0f || Fy != 0.0f || Fz != 0.0f);
                            float ueX = ux, ueY = uy, ueZ = uz, ueSqr = usqr;
                            if (hasForce) {
                                const float half = 0.5f / rho;
                                ueX += Fx * half; ueY += Fy * half; ueZ += Fz * half;
                                ueSqr = ueX*ueX + ueY*ueY + ueZ*ueZ;
                            }

                            if (colMode == LBMCollisionMode::MRT) {
                                collideCellMRT(cellF, rho, ueX, ueY, ueZ, ueSqr, invTau, hasForce, Fx, Fy, Fz, negPops);
                            } else if (colMode == LBMCollisionMode::Regularized) {
                                collideCellRegularized(cellF, rho, ueX, ueY, ueZ, ueSqr, invTau, hasForce, Fx, Fy, Fz, negPops);
                            } else {
                                const bool trt = (colMode == LBMCollisionMode::TRT);
                                const float sMinus = trt ? trtRelaxationMinus(invTau) : invTau;
                                collideCellBGKOrTRT(cellF, rho, ueX, ueY, ueZ, ueSqr, invTau, trt, sMinus, hasForce, Fx, Fy, Fz, negPops);
                            }

                            for (int qi = 0; qi < Q; ++qi) {
                                fPtr[(size_t)qi * totalSz + (size_t)cell] = cellF[qi];
                            }

                            rhoPtr[cell] = rho;
                            if (hasForce) {
                                const float halfInvRho = 0.5f / rho;
                                uxPtr[cell] = ux + Fx * halfInvRho;
                                uyPtr[cell] = uy + Fy * halfInvRho;
                                uzPtr[cell] = uz + Fz * halfInvRho;
                            } else {
                                uxPtr[cell] = ux; uyPtr[cell] = uy; uzPtr[cell] = uz;
                            }

                            float tke = 0.0f;
                            if (turbMode != LBMTurbulenceModel::None) {
                                const float nut = nuTPtr[cell];
                                const float tkeLb = (turbMode == LBMTurbulenceModel::WALE)
                                    ? (nut * strainMag)
                                    : ((CsCfg * strainMag) * (CsCfg * strainMag));
                                tke = tkeLb * velScale2;
                                if (!std::isfinite(tke) || tke < 0.0f) tke = 0.0f;
                                if (tke > 1.0e6f) tke = 1.0e6f;
                            }
                            tkePtr[cell] = tke;

                            const float velMag = std::sqrt(usqr);
                            if (velMag > tMaxVel) tMaxVel = velMag;
                            avgRhoAcc += rho;
                            kineticAcc += usqr;
                            tkeAcc += tke;
                        }
                    }
                }
            } else {
                for (int z = tile.z0; z < tile.z1; ++z) {
                    for (int y = tile.y0; y < tile.y1; ++y) {
                        const int rowBase = (z*Ny + y)*Nx;
                        for (int x = tile.x0; x < tile.x1; ++x) {
                            const int cell = rowBase + x;
                            if (solidPtr[cell] || groundPtr[cell]) {
                                rhoPtr[cell] = 1.0f;
                                uxPtr[cell] = 0.0f; uyPtr[cell] = 0.0f; uzPtr[cell] = 0.0f;
                                tkePtr[cell] = 0.0f; strainPtr[cell] = 0.0f;
                                continue;
                            }

                            float cellF[19];
                            float rho = 0.0f, ux = 0.0f, uy = 0.0f, uz = 0.0f;
                            for (int qi = 0; qi < Q; ++qi) {
                                float fi = fPtr[(size_t)qi * totalSz + (size_t)cell];
                                if (!std::isfinite(fi)) { fi = w[qi]; nanCount++; badPops++; }
                                if (fi < -1.0f || fi > 10.0f) { fi = w[qi]; badPops++; }
                                cellF[qi] = fi;
                                rho += fi;
                                ux += fi * (float)c[qi][0];
                                uy += fi * (float)c[qi][1];
                                uz += fi * (float)c[qi][2];
                            }
                            if (!std::isfinite(rho)) { rhoNonFin++; nanCount++; rho = 1.0f; }
                            else if (rho < 0.5f || rho > 1.5f) { rhoOut++; nanCount++; rho = 1.0f; }
                            const float invRho = 1.0f / rho;
                            ux *= invRho; uy *= invRho; uz *= invRho;
                            if (!std::isfinite(ux) || !std::isfinite(uy) || !std::isfinite(uz)) { ux = 0; uy = 0; uz = 0; nanCount++; }

                            bool isInlet = false, isOutlet = false;
                            if (flowAxis == 0) {
                                isInlet  = (flowSign > 0) ? (x == 0)     : (x == Nx-1);
                                isOutlet = (flowSign > 0) ? (x == Nx-1)  : (x == 0);
                            } else if (flowAxis == 1) {
                                isInlet  = (flowSign > 0) ? (y == 0)     : (y == Ny-1);
                                isOutlet = (flowSign > 0) ? (y == Ny-1)  : (y == 0);
                            } else {
                                isInlet  = (flowSign > 0) ? (z == 0)     : (z == Nz-1);
                                isOutlet = (flowSign > 0) ? (z == Nz-1)  : (z == 0);
                            }

                            if (isInlet && !lbmParams.periodicX && !flagshipBC) {
                                rho = 1.0f;
                                ux = stepInUx; uy = stepInUy; uz = stepInUz;
                            }

                            float usqr = ux*ux + uy*uy + uz*uz;
                            if (usqr > 0.09f) {
                                uLim++;
                                float sc = sqrtf(0.09f / usqr);
                                ux *= sc; uy *= sc; uz *= sc;
                                usqr = ux*ux + uy*uy + uz*uz;
                            }

                            float tauEff = tau0;
                            float strainMag = 0.0f;
                            if (turbMode != LBMTurbulenceModel::None && !isInlet && !isOutlet) {
                                strainMag = strainPtr[cell];
                                const float nut = nuTPtr[cell];
                                if (nut > 0.0f) {
                                    tauEff = tau0 + nut * 3.0f;
                                    if (tauEff > 1.5f) tauEff = 1.5f;
                                }
                            } else {
                                strainPtr[cell] = 0.0f;
                            }

                            if (spongeN > 0 && !isInlet) {
                                int distOut = 9999;
                                if (flowAxis == 0) distOut = (flowSign > 0) ? (Nx - 1 - x) : x;
                                else if (flowAxis == 1) distOut = (flowSign > 0) ? (Ny - 1 - y) : y;
                                else distOut = (flowSign > 0) ? (Nz - 1 - z) : z;
                                if (distOut >= 0 && distOut < spongeN) {
                                    float xi = 1.0f - (float)distOut / (float)spongeN;
                                    tauEff = std::min(1.8f, tauEff + spongeStr * xi * xi);
                                }
                            }
                            const float invTau = 1.0f / tauEff;

                            float Fx = lbmParams.bodyForceX;
                            float Fy = lbmParams.bodyForceY + (hasBuoyancy ? thermalBuoyancyY[cell] : 0.0f);
                            float Fz = lbmParams.bodyForceZ;
                            const bool hasForce = hasExtForce && (Fx != 0.0f || Fy != 0.0f || Fz != 0.0f);
                            float ueX = ux, ueY = uy, ueZ = uz, ueSqr = usqr;
                            if (hasForce) {
                                const float half = 0.5f / rho;
                                ueX += Fx * half; ueY += Fy * half; ueZ += Fz * half;
                                ueSqr = ueX*ueX + ueY*ueY + ueZ*ueZ;
                            }

                            if (colMode == LBMCollisionMode::MRT) {
                                collideCellMRT(cellF, rho, ueX, ueY, ueZ, ueSqr, invTau, hasForce, Fx, Fy, Fz, negPops);
                            } else if (colMode == LBMCollisionMode::Regularized) {
                                collideCellRegularized(cellF, rho, ueX, ueY, ueZ, ueSqr, invTau, hasForce, Fx, Fy, Fz, negPops);
                            } else {
                                const bool trt = (colMode == LBMCollisionMode::TRT);
                                const float sMinus = trt ? trtRelaxationMinus(invTau) : invTau;
                                collideCellBGKOrTRT(cellF, rho, ueX, ueY, ueZ, ueSqr, invTau, trt, sMinus, hasForce, Fx, Fy, Fz, negPops);
                            }

                            for (int qi = 0; qi < Q; ++qi) {
                                fPtr[(size_t)qi * totalSz + (size_t)cell] = cellF[qi];
                            }

                            rhoPtr[cell] = rho;
                            if (hasForce) {
                                const float halfInvRho = 0.5f / rho;
                                uxPtr[cell] = ux + Fx * halfInvRho;
                                uyPtr[cell] = uy + Fy * halfInvRho;
                                uzPtr[cell] = uz + Fz * halfInvRho;
                            } else {
                                uxPtr[cell] = ux; uyPtr[cell] = uy; uzPtr[cell] = uz;
                            }

                            float tke = 0.0f;
                            if (turbMode != LBMTurbulenceModel::None) {
                                const float nut = nuTPtr[cell];
                                const float tkeLb = (turbMode == LBMTurbulenceModel::WALE)
                                    ? (nut * strainMag)
                                    : ((CsCfg * strainMag) * (CsCfg * strainMag));
                                tke = tkeLb * velScale2;
                                if (!std::isfinite(tke) || tke < 0.0f) tke = 0.0f;
                                if (tke > 1.0e6f) tke = 1.0e6f;
                            }
                            tkePtr[cell] = tke;

                            const float velMag = std::sqrt(usqr);
                            if (velMag > tMaxVel) tMaxVel = velMag;
                            avgRhoAcc += rho;
                            kineticAcc += usqr;
                            tkeAcc += tke;
                        }
                    }
                }
            }
        }
        #ifdef _OPENMP
        #pragma omp critical
        {
            if (tMaxVel > maxVelGlobal) maxVelGlobal = tMaxVel;
        }
        }
        #else
        if (tMaxVel > maxVelGlobal) maxVelGlobal = tMaxVel;
        #endif

        if (nanCount > total/10) {
            std::cout << "[LBM] Warning: many NaN/invalid (" << nanCount << ") — possible instability, resetting" << std::endl;
            DBG_ERROR("LBM неустойчив: %d из %d ячеек стали NaN/Inf на шаге %d — решатель будет перезапущен",
                      nanCount, total, lbmCurrentStep);
            hasDiverged = true;
            break;
        }

        // 3) Перенос (pull streaming, SoA) — непрерывное копирование по оси X во внутренних тайлах
        #ifdef _OPENMP
        #pragma omp parallel for schedule(dynamic, 4)
        #endif
        for (int ti = 0; ti < numTiles; ++ti) {
            const LBMTile& tile = s_tiles[ti];
            TileMemAccum memAcc{};
            if (tile.kind == TILE_ALL_SOLID) { s_tileMem[ti] = memAcc; continue; }

            if (tile.kind == TILE_FLUID_INTERIOR) {
                const int len = tile.x1 - tile.x0;
                for (int qi = 0; qi < Q; ++qi) {
                    const size_t qBase = (size_t)qi * totalSz;
                    const int off = offQ[qi];
                    for (int z = tile.z0; z < tile.z1; ++z) {
                        for (int y = tile.y0; y < tile.y1; ++y) {
                            const size_t dstIdx = qBase + (size_t)(z*Ny + y)*Nx + tile.x0;
                            std::memcpy(fNextPtr + dstIdx, fPtr + dstIdx + off, (size_t)len * sizeof(float));
                        }
                    }
                }
            } else {
                for (int z = tile.z0; z < tile.z1; ++z) {
                    for (int y = tile.y0; y < tile.y1; ++y) {
                        const int rowBase = (z*Ny + y)*Nx;
                        for (int x = tile.x0; x < tile.x1; ++x) {
                            const int dest = rowBase + x;
                            if (solidPtr[dest] || groundPtr[dest]) continue;
                            for (int qi = 0; qi < Q; ++qi) {
                                int sx = x - c[qi][0];
                                int sy = y - c[qi][1];
                                int sz = z - c[qi][2];
                                if (lbmParams.periodicX) {
                                    if (sx < 0) sx += Nx;
                                    else if (sx >= Nx) sx -= Nx;
                                }
                                if (lbmParams.periodicZ) {
                                    if (sz < 0) sz += Nz;
                                    else if (sz >= Nz) sz -= Nz;
                                }
                                float* __restrict dstCell = fNextPtr + (size_t)qi * totalSz + (size_t)dest;
                                if (sx < 0 || sx >= Nx || sy < 0 || sy >= Ny || sz < 0 || sz >= Nz) {
                                    if (flagshipBC) {
                                        const bool oob[3] = {
                                            (sx < 0 || sx >= Nx),
                                            (sy < 0 || sy >= Ny),
                                            (sz < 0 || sz >= Nz)
                                        };
                                        const float stepInVec[3] = { stepInUx, stepInUy, stepInUz };
                                        bool hasAngledLat = false;
                                        for (int ax = 0; ax < 3; ++ax) {
                                            if (ax != flowAxis && oob[ax] && std::fabs(stepInVec[ax]) > 1e-4f) {
                                                hasAngledLat = true;
                                                break;
                                            }
                                        }
                                        if (!oob[flowAxis] && !hasAngledLat) {
                                            int rq = qi;
                                            if (oob[0]) rq = reflX[rq];
                                            if (oob[1]) rq = reflY[rq];
                                            if (oob[2]) rq = reflZ[rq];
                                            *dstCell = fPtr[(size_t)rq * totalSz + (size_t)dest];
                                        } else {
                                            *dstCell = fPtr[(size_t)qi * totalSz + (size_t)dest];
                                        }
                                    } else {
                                        *dstCell = fPtr[(size_t)qi * totalSz + (size_t)dest];
                                    }
                                    continue;
                                }
                                const int src = (sz*Ny + sy)*Nx + sx;
                                if (solidPtr[src]) {
                                    const float fOppDest = fPtr[(size_t)opp[qi] * totalSz + (size_t)dest];
                                    if (qi == 0) {
                                        *dstCell = fOppDest;
                                        continue;
                                    }
                                    float qLink = 0.5f;
                                    float fBounced = fOppDest;
                                    if (useBFL) {
                                        float df = sdfPtr[dest];
                                        float ds = sdfPtr[src];
                                        float denom = df - ds;
                                        qLink = (df > 0.0f && df < 1e5f && ds <= 0.0f && denom > 1e-8f)
                                              ? glm::clamp(df / denom, 0.05f, 0.95f) : 0.5f;
                                        if (qLink < 0.5f) {
                                            int fx2 = x + c[qi][0], fy2 = y + c[qi][1], fz2 = z + c[qi][2];
                                            if (fx2 >= 0 && fx2 < Nx && fy2 >= 0 && fy2 < Ny && fz2 >= 0 && fz2 < Nz) {
                                                int f2 = (fz2*Ny + fy2)*Nx + fx2;
                                                if (!solidPtr[f2] && !groundPtr[f2]) {
                                                    fBounced = 2.0f * qLink * fOppDest
                                                             + (1.0f - 2.0f * qLink) * fPtr[(size_t)opp[qi] * totalSz + (size_t)f2];
                                                } else {
                                                    qLink = 0.5f;
                                                }
                                            } else {
                                                qLink = 0.5f;
                                            }
                                        } else {
                                            float inv2q = 0.5f / qLink;
                                            fBounced = inv2q * fOppDest
                                                     + (1.0f - inv2q) * fPtr[(size_t)qi * totalSz + (size_t)dest];
                                        }
                                    }

                                    const double rx = ((double)x + 0.5 - (double)qLink * (double)c[qi][0]) - comCellX;
                                    const double ry = ((double)y + 0.5 - (double)qLink * (double)c[qi][1]) - comCellY;
                                    const double rz = ((double)z + 0.5 - (double)qLink * (double)c[qi][2]) - comCellZ;

                                    if (movingBody) {
                                        double uwx = (double)mLinLB.x + ((double)mAngLB.y * rz - (double)mAngLB.z * ry);
                                        double uwy = (double)mLinLB.y + ((double)mAngLB.z * rx - (double)mAngLB.x * rz);
                                        double uwz = (double)mLinLB.z + ((double)mAngLB.x * ry - (double)mAngLB.y * rx);
                                        const double uw2 = uwx*uwx + uwy*uwy + uwz*uwz;
                                        if (uw2 > 0.0625) {
                                            const double sc = 0.25 / std::sqrt(uw2);
                                            uwx *= sc; uwy *= sc; uwz *= sc;
                                        }
                                        const double cuw = (double)c[qi][0]*uwx + (double)c[qi][1]*uwy + (double)c[qi][2]*uwz;
                                        const double rhoW = (double)glm::clamp(rhoPtr[dest], 0.5f, 1.5f);
                                        const double wallGain = (useBFL && qLink >= 0.5f) ? (3.0 / (double)qLink) : 6.0;
                                        fBounced += (float)(wallGain * (double)w[qi] * rhoW * cuw);
                                    }

                                    *dstCell = fBounced;

                                    const double dm = (double)fOppDest + (double)fBounced - 2.0 * (double)w[qi];
                                    const double dfx = -dm * (double)c[qi][0];
                                    const double dfy = -dm * (double)c[qi][1];
                                    const double dfz = -dm * (double)c[qi][2];
                                    memAcc.fx += dfx;
                                    memAcc.fy += dfy;
                                    memAcc.fz += dfz;
                                    memAcc.mx += ry * dfz - rz * dfy;
                                    memAcc.my += rz * dfx - rx * dfz;
                                    memAcc.mz += rx * dfy - ry * dfx;
                                } else if (groundPtr[src]) {
                                    *dstCell = fPtr[(size_t)opp[qi] * totalSz + (size_t)dest];
                                } else {
                                    *dstCell = fPtr[(size_t)qi * totalSz + (size_t)src];
                                }
                            }
                        }
                    }
                }
            }
            s_tileMem[ti] = memAcc;
        }

        {
            double fxSum = 0.0, fySum = 0.0, fzSum = 0.0;
            double mxSum = 0.0, mySum = 0.0, mzSum = 0.0;
            for (int ti = 0; ti < numTiles; ++ti) {
                fxSum += s_tileMem[ti].fx;
                fySum += s_tileMem[ti].fy;
                fzSum += s_tileMem[ti].fz;
                mxSum += s_tileMem[ti].mx;
                mySum += s_tileMem[ti].my;
                mzSum += s_tileMem[ti].mz;
            }
            glm::vec3& memFRef = st ? st->memForceLB  : s_memForceLB;
            glm::vec3& memMRef = st ? st->memMomentLB : s_memMomentLB;
            bool&      memVRef = st ? st->memValid    : s_memValid;
            memFRef = glm::vec3((float)fxSum, (float)fySum, (float)fzSum);
            memMRef = glm::vec3((float)mxSum, (float)mySum, (float)mzSum);
            memVRef = std::isfinite(memFRef.x) && std::isfinite(memFRef.y) && std::isfinite(memFRef.z) &&
                      std::isfinite(memMRef.x) && std::isfinite(memMRef.y) && std::isfinite(memMRef.z);
        }

        // 4) Вход и выход (SoA)
        if (!lbmParams.periodicX) {
            // Guo (2002) Non-Equilibrium Extrapolation outlet with rho_ref = 1.0
            // plus low-bandwidth global mass-conservation PI feedback (AI_PHYSICS_CONTRACT §2.2)
            // so acoustic round-trip delay L/cs cannot excite density oscillations.
            const float prevMassErr = (std::isfinite(avgRhoRef) && avgRhoRef > 0.5f && avgRhoRef < 1.5f)
                                    ? (avgRhoRef - 1.0f) : 0.0f;
            massIntRef = glm::clamp(massIntRef + 0.001f * prevMassErr, -0.05f, 0.05f);
            const float outletRhoRef = glm::clamp(1.0f - 0.15f * prevMassErr - massIntRef, 0.94f, 1.06f);

            auto applyNonEqOutlet = [&](int cellOut, int cellNb, int outAxis, int outSign) {
                if (cellNb < 0 || cellNb >= total || solidPtr[cellNb] || groundPtr[cellNb]) return;
                float rhoNb = 0.0f, uxNb = 0.0f, uyNb = 0.0f, uzNb = 0.0f;
                for (int qi = 0; qi < Q; ++qi) {
                    float v = fNextPtr[(size_t)qi * totalSz + (size_t)cellNb];
                    rhoNb += v;
                    uxNb += v * (float)c[qi][0];
                    uyNb += v * (float)c[qi][1];
                    uzNb += v * (float)c[qi][2];
                }
                if (!std::isfinite(rhoNb) || rhoNb < 0.7f || rhoNb > 1.3f) rhoNb = 1.0f;
                float invR = 1.0f / rhoNb;
                uxNb *= invR; uyNb *= invR; uzNb *= invR;
                float usNb = uxNb*uxNb + uyNb*uyNb + uzNb*uzNb;
                if (usNb > 0.08f) { float sc = sqrtf(0.08f/usNb); uxNb*=sc; uyNb*=sc; uzNb*=sc; usNb = 0.08f; }
                const float rhoOut = lbmParams.useConvectiveOutlet
                                   ? (0.50f * rhoNb + 0.50f * outletRhoRef)
                                   : outletRhoRef;
                for (int qi = 0; qi < Q; ++qi) {
                    if (c[qi][outAxis] * outSign >= 0) continue;
                    float feqOut = equilibriumKernel(qi, rhoOut, uxNb, uyNb, uzNb, usNb);
                    float feqNb  = equilibriumKernel(qi, rhoNb, uxNb, uyNb, uzNb, usNb);
                    float fneq   = fNextPtr[(size_t)qi * totalSz + (size_t)cellNb] - feqNb;
                    fNextPtr[(size_t)qi * totalSz + (size_t)cellOut] = feqOut + fneq;
                }
            };

            if (flagshipBC) {
                auto applyNonEqInlet = [&](int cellInlet, int cellNb) {
                    if (cellNb < 0 || cellNb >= total || solidPtr[cellNb] || groundPtr[cellNb]) {
                        float usqr = stepInUx*stepInUx + stepInUy*stepInUy + stepInUz*stepInUz;
                        for (int qi = 0; qi < Q; ++qi)
                            fNextPtr[(size_t)qi * totalSz + (size_t)cellInlet] =
                                computeEquilibriumFast(qi, 1.0f, stepInUx, stepInUy, stepInUz, usqr);
                        return;
                    }
                    float rhoNb = 0.0f, uxNb = 0.0f, uyNb = 0.0f, uzNb = 0.0f;
                    for (int qi = 0; qi < Q; ++qi) {
                        float v = fNextPtr[(size_t)qi * totalSz + (size_t)cellNb];
                        rhoNb += v;
                        uxNb += v * (float)c[qi][0];
                        uyNb += v * (float)c[qi][1];
                        uzNb += v * (float)c[qi][2];
                    }
                    if (!std::isfinite(rhoNb) || rhoNb < 0.85f || rhoNb > 1.15f) rhoNb = 1.0f;
                    float invR = 1.0f / rhoNb;
                    uxNb *= invR; uyNb *= invR; uzNb *= invR;
                    float usNb = uxNb*uxNb + uyNb*uyNb + uzNb*uzNb;
                    if (usNb > 0.09f) { float sc = sqrtf(0.09f/usNb); uxNb*=sc; uyNb*=sc; uzNb*=sc; usNb = 0.09f; }
                    float usIn = stepInUx*stepInUx + stepInUy*stepInUy + stepInUz*stepInUz;
                    const float rhoIn = 0.20f * rhoNb + 0.80f * 1.0f;
                    for (int qi = 0; qi < Q; ++qi) {
                        float feqIn = equilibriumKernel(qi, rhoIn, stepInUx, stepInUy, stepInUz, usIn);
                        float feqNb = equilibriumKernel(qi, rhoNb, uxNb, uyNb, uzNb, usNb);
                        float fneq  = fNextPtr[(size_t)qi * totalSz + (size_t)cellNb] - feqNb;
                        fNextPtr[(size_t)qi * totalSz + (size_t)cellInlet] = feqIn + fneq;
                    }
                };

                // Боковые открытые границы при косом обдуве (flowAzimuth/flowElevation != 0):
                // наветренная грань впускает поток, подветренная выпускает без отражения от «стенки».
                const float stepInVec[3] = { stepInUx, stepInUy, stepInUz };
                const int dims[3] = { Nx, Ny, Nz };
                const int mainInCoord  = (flowSign > 0) ? 0 : (dims[flowAxis] - 1);
                const int mainOutCoord = (flowSign > 0) ? (dims[flowAxis] - 1) : 0;
                for (int lat = 0; lat < 3; ++lat) {
                    if (lat == flowAxis) continue;
                    if (lat == 0 && lbmParams.periodicX) continue;
                    if (lat == 2 && lbmParams.periodicZ) continue;
                    if (std::fabs(stepInVec[lat]) <= 1e-4f) continue;
                    const int latSign = (stepInVec[lat] > 0.0f) ? 1 : -1;
                    const int outCoord = (latSign > 0) ? (dims[lat] - 1) : 0;
                    const int outNb    = (latSign > 0) ? (dims[lat] - 2) : 1;
                    const int axA = (lat == 0) ? 1 : 0;
                    const int axB = (lat == 2) ? 1 : 2;
                    const int nA = dims[axA];
                    const int nB = dims[axB];
                    #ifdef _OPENMP
                    #pragma omp parallel for
                    #endif
                    for (int b = 0; b < nB; ++b) {
                        for (int a = 0; a < nA; ++a) {
                            int p[3];
                            p[axA] = a; p[axB] = b; p[lat] = outCoord;
                            if (p[flowAxis] == mainInCoord) continue;
                            const int cOut = (p[2]*Ny + p[1])*Nx + p[0];
                            if (solidPtr[cOut] || groundPtr[cOut]) continue;
                            p[lat] = outNb;
                            const int cNb = (p[2]*Ny + p[1])*Nx + p[0];
                            applyNonEqOutlet(cOut, cNb, lat, latSign);
                        }
                    }
                }

                if (flowAxis == 0) {
                    const int ix = (flowSign > 0) ? 0 : Nx-1;
                    const int ixNb = (flowSign > 0) ? 1 : Nx-2;
                    const int ox = (flowSign > 0) ? Nx-1 : 0;
                    const int oxNb = (flowSign > 0) ? Nx-2 : 1;
                    #ifdef _OPENMP
                    #pragma omp parallel for
                    #endif
                    for (int z = 0; z < Nz; ++z)
                        for (int y = 0; y < Ny; ++y) {
                            const int cOut = (z*Ny + y)*Nx + ox;
                            if (!solidPtr[cOut] && !groundPtr[cOut]) applyNonEqOutlet(cOut, (z*Ny + y)*Nx + oxNb, 0, flowSign);
                            const int cIn = (z*Ny + y)*Nx + ix;
                            if (!solidPtr[cIn] && !groundPtr[cIn]) applyNonEqInlet(cIn, (z*Ny + y)*Nx + ixNb);
                        }
                } else if (flowAxis == 1) {
                    const int iy = (flowSign > 0) ? 0 : Ny-1;
                    const int iyNb = (flowSign > 0) ? 1 : Ny-2;
                    const int oy = (flowSign > 0) ? Ny-1 : 0;
                    const int oyNb = (flowSign > 0) ? Ny-2 : 1;
                    #ifdef _OPENMP
                    #pragma omp parallel for
                    #endif
                    for (int z = 0; z < Nz; ++z)
                        for (int x = 0; x < Nx; ++x) {
                            const int cOut = (z*Ny + oy)*Nx + x;
                            if (!solidPtr[cOut] && !groundPtr[cOut]) applyNonEqOutlet(cOut, (z*Ny + oyNb)*Nx + x, 1, flowSign);
                            const int cIn = (z*Ny + iy)*Nx + x;
                            if (!solidPtr[cIn] && !groundPtr[cIn]) applyNonEqInlet(cIn, (z*Ny + iyNb)*Nx + x);
                        }
                } else {
                    const int iz = (flowSign > 0) ? 0 : Nz-1;
                    const int izNb = (flowSign > 0) ? 1 : Nz-2;
                    const int oz = (flowSign > 0) ? Nz-1 : 0;
                    const int ozNb = (flowSign > 0) ? Nz-2 : 1;
                    #ifdef _OPENMP
                    #pragma omp parallel for
                    #endif
                    for (int y = 0; y < Ny; ++y)
                        for (int x = 0; x < Nx; ++x) {
                            const int cOut = (oz*Ny + y)*Nx + x;
                            if (!solidPtr[cOut] && !groundPtr[cOut]) applyNonEqOutlet(cOut, (ozNb*Ny + y)*Nx + x, 2, flowSign);
                            const int cIn = (iz*Ny + y)*Nx + x;
                            if (!solidPtr[cIn] && !groundPtr[cIn]) applyNonEqInlet(cIn, (izNb*Ny + y)*Nx + x);
                        }
                }

                for (int lat = 0; lat < 3; ++lat) {
                    if (lat == flowAxis) continue;
                    if (lat == 0 && lbmParams.periodicX) continue;
                    if (lat == 2 && lbmParams.periodicZ) continue;
                    if (std::fabs(stepInVec[lat]) <= 1e-4f) continue;
                    const int latSign = (stepInVec[lat] > 0.0f) ? 1 : -1;
                    const int inCoord = (latSign > 0) ? 0 : (dims[lat] - 1);
                    const int inNb    = (latSign > 0) ? 1 : (dims[lat] - 2);
                    const int axA = (lat == 0) ? 1 : 0;
                    const int axB = (lat == 2) ? 1 : 2;
                    const int nA = dims[axA];
                    const int nB = dims[axB];
                    #ifdef _OPENMP
                    #pragma omp parallel for
                    #endif
                    for (int b = 0; b < nB; ++b) {
                        for (int a = 0; a < nA; ++a) {
                            int p[3];
                            p[axA] = a; p[axB] = b; p[lat] = inCoord;
                            if (p[flowAxis] == mainOutCoord) continue;
                            const int cIn = (p[2]*Ny + p[1])*Nx + p[0];
                            if (solidPtr[cIn] || groundPtr[cIn]) continue;
                            p[lat] = inNb;
                            const int cNb = (p[2]*Ny + p[1])*Nx + p[0];
                            applyNonEqInlet(cIn, cNb);
                        }
                    }
                }
            } else {
                if (flowAxis == 0) {
                    int ix = (flowSign > 0) ? 0 : Nx-1;
                    float usqr = stepInUx*stepInUx + stepInUy*stepInUy + stepInUz*stepInUz;
                    #ifdef _OPENMP
                    #pragma omp parallel for
                    #endif
                    for (int z = 0; z < Nz; ++z)
                        for (int y = 0; y < Ny; ++y) {
                            int cell = (z*Ny + y)*Nx + ix;
                            if (!solidPtr[cell] && !groundPtr[cell])
                                for (int qi = 0; qi < Q; ++qi)
                                    fNextPtr[(size_t)qi * totalSz + (size_t)cell] = computeEquilibriumFast(qi, 1.0f, stepInUx, stepInUy, stepInUz, usqr);
                        }
                } else if (flowAxis == 1) {
                    int iy = (flowSign > 0) ? 0 : Ny-1;
                    float usqr = stepInUx*stepInUx + stepInUy*stepInUy + stepInUz*stepInUz;
                    #ifdef _OPENMP
                    #pragma omp parallel for
                    #endif
                    for (int z = 0; z < Nz; ++z)
                        for (int x = 0; x < Nx; ++x) {
                            int cell = (z*Ny + iy)*Nx + x;
                            if (!solidPtr[cell] && !groundPtr[cell])
                                for (int qi = 0; qi < Q; ++qi)
                                    fNextPtr[(size_t)qi * totalSz + (size_t)cell] = computeEquilibriumFast(qi, 1.0f, stepInUx, stepInUy, stepInUz, usqr);
                        }
                } else {
                    int iz = (flowSign > 0) ? 0 : Nz-1;
                    float usqr = stepInUx*stepInUx + stepInUy*stepInUy + stepInUz*stepInUz;
                    #ifdef _OPENMP
                    #pragma omp parallel for
                    #endif
                    for (int y = 0; y < Ny; ++y)
                        for (int x = 0; x < Nx; ++x) {
                            int cell = (iz*Ny + y)*Nx + x;
                            if (!solidPtr[cell] && !groundPtr[cell])
                                for (int qi = 0; qi < Q; ++qi)
                                    fNextPtr[(size_t)qi * totalSz + (size_t)cell] = computeEquilibriumFast(qi, 1.0f, stepInUx, stepInUy, stepInUz, usqr);
                        }
                }

                if (lbmParams.useConvectiveOutlet) {
                    if (flowAxis == 0) {
                        const int ox = (flowSign > 0) ? Nx-1 : 0;
                        const int ix = (flowSign > 0) ? Nx-2 : 1;
                        #ifdef _OPENMP
                        #pragma omp parallel for
                        #endif
                        for (int z = 0; z < Nz; ++z)
                            for (int y = 0; y < Ny; ++y) {
                                const int cellOut = (z*Ny + y)*Nx + ox;
                                if (!solidPtr[cellOut] && !groundPtr[cellOut])
                                    applyNonEqOutlet(cellOut, (z*Ny + y)*Nx + ix, 0, flowSign);
                            }
                    } else if (flowAxis == 1) {
                        const int oy = (flowSign > 0) ? Ny-1 : 0;
                        const int iy = (flowSign > 0) ? Ny-2 : 1;
                        #ifdef _OPENMP
                        #pragma omp parallel for
                        #endif
                        for (int z = 0; z < Nz; ++z)
                            for (int x = 0; x < Nx; ++x) {
                                const int cellOut = (z*Ny + oy)*Nx + x;
                                if (!solidPtr[cellOut] && !groundPtr[cellOut])
                                    applyNonEqOutlet(cellOut, (z*Ny + iy)*Nx + x, 1, flowSign);
                            }
                    } else {
                        const int oz = (flowSign > 0) ? Nz-1 : 0;
                        const int iz = (flowSign > 0) ? Nz-2 : 1;
                        #ifdef _OPENMP
                        #pragma omp parallel for
                        #endif
                        for (int y = 0; y < Ny; ++y)
                            for (int x = 0; x < Nx; ++x) {
                                const int cellOut = (oz*Ny + y)*Nx + x;
                                if (!solidPtr[cellOut] && !groundPtr[cellOut])
                                    applyNonEqOutlet(cellOut, (iz*Ny + y)*Nx + x, 2, flowSign);
                            }
                    }
                }
            }
        }

        f.swap(fNext);
        fPtr = f.data();
        fNextPtr = fNext.data();

        if (!st && thermalParams.enabled)
            thermalStep(uxVec.data(), uyVec.data(), uzVec.data());

        curStepRef++;
        avgRhoRef = (float)(avgRhoAcc / sFluidCells);
        avgKERef = (float)(kineticAcc / sFluidCells);
        maxVelLBRef = maxVelGlobal;
        tkeScalarRef = (float)(tkeAcc / sFluidCells);
        maxNuTRef = (nu0 > 1e-9f) ? (maxNuTLocal / nu0) : 0.0f;
        lastEnstRef = (float)(0.5 * enstrophyAcc / (double)sFluidCells) * velScale2;

        float scale = sanitizeVelScale(flowSpeed, U0mag);
        maxVelWRef = maxVelGlobal * scale;

        negPopsRef = negPops;
        badPopsRef = badPops;
        rhoOutRef  = rhoOut;
        rhoNanRef  = rhoNonFin;
        uLimRef    = uLim;
        convRef = std::fabs(avgKERef - prevKinetic);
        prevKinetic = avgKERef;
        convergedRef = (convRef < lbmParams.convergenceThreshold);

        if (!std::isfinite(avgRhoRef) || avgRhoRef > 1.2f || avgRhoRef < 0.8f) {
            std::cout << "[LBM] Divergence detected rho=" << avgRhoRef << " — resetting" << std::endl;
            DBG_ERROR("LBM разошёлся: rho=%.6f вне диапазона 0.8..1.2 на шаге %d (скорость потока %.3f м/с) — перезапуск",
                      avgRhoRef, curStepRef, flowSpeed);
            hasDiverged = true;
            break;
        }
    }

    if (hasDiverged) {
        float inUx2, inUy2, inUz2;
        computeInletVelocityLB(inUx2, inUy2, inUz2);
        float usqr = inUx2*inUx2 + inUy2*inUy2 + inUz2*inUz2;
        #ifdef _OPENMP
        #pragma omp parallel for
        #endif
        for (int cell = 0; cell < total; ++cell) {
            if (lbmIsSolid[cell] || lbmIsGround[cell]) continue;
            for (int qi = 0; qi < Q; ++qi) {
                f[(size_t)qi * totalSz + (size_t)cell] = computeEquilibriumFast(qi, 1.0f, inUx2, inUy2, inUz2, usqr);
            }
            rhoVec[cell] = 1.0f;
            uxVec[cell] = inUx2; uyVec[cell] = inUy2; uzVec[cell] = inUz2;
        }
        avgRhoRef = 1.0f;
        avgKERef = usqr;
    }

    if (updateWorldFields || hasDiverged) {
        float inUx2, inUy2, inUz2;
        computeInletVelocityLB(inUx2, inUy2, inUz2);
        float U0mag2 = std::sqrt(inUx2*inUx2 + inUy2*inUy2 + inUz2*inUz2);
        if (!std::isfinite(U0mag2) || U0mag2 < 1e-6f) U0mag2 = 0.08f;
        float scale = sanitizeVelScale(flowSpeed, U0mag2);
        float* __restrict uxW = uxWVec.data();
        float* __restrict uyW = uyWVec.data();
        float* __restrict uzW = uzWVec.data();
        float* __restrict pPtr = pressVec.data();
        const char* __restrict solidPtr2 = lbmIsSolid.data();
        const char* __restrict groundPtr2 = lbmIsGround.data();
        const float rho0 = airDensity;
        const float pFactor = cs2 * scale * scale * rho0;
        long long pBad = 0;
        float pMin = 1e30f, pMax = -1e30f;

        static std::vector<float> s_syncPrevRho;
        static int s_syncPrevTotal = -1;
        static int s_syncPrevStep  = -1;
        static float s_syncPrevMaxVelLB = 0.0f;
        std::vector<float>& prevRho = st ? st->prevRho : s_syncPrevRho;
        int& prevTotal = st ? st->prevTotal : s_syncPrevTotal;
        int& prevStep  = st ? st->prevStep  : s_syncPrevStep;
        float& prevMaxVelLB = st ? st->prevMaxVelLB : s_syncPrevMaxVelLB;

        bool residualValid = ((int)prevRho.size() == total && prevTotal == total &&
                              prevStep >= 0 && curStepRef >= prevStep);
        if ((int)prevRho.size() != total) {
            try { prevRho.assign((size_t)total, 1.0f); } catch (...) { prevRho.clear(); }
        }
        double sumSq = 0.0;
        int nSampled = 0;
        float* prevRhoPtr = prevRho.data();
        const bool doRes = residualValid && ((int)prevRho.size() == total);

        #ifdef _OPENMP
        #pragma omp parallel reduction(+:pBad,sumSq,nSampled)
        {
        float tPMin = 1e30f, tPMax = -1e30f;
        #pragma omp for nowait
        #else
        float tPMin = 1e30f, tPMax = -1e30f;
        #endif
        for (int cell = 0; cell < total; ++cell) {
            if (solidPtr2[cell] || groundPtr2[cell]) {
                uxW[cell] = 0; uyW[cell] = 0; uzW[cell] = 0;
                pPtr[cell] = 0;
                if (doRes) prevRhoPtr[cell] = 1.0f;
            } else {
                float ux = uxPtr[cell], uy = uyPtr[cell], uz = uzPtr[cell];
                if (!std::isfinite(ux)) ux = 0;
                if (!std::isfinite(uy)) uy = 0;
                if (!std::isfinite(uz)) uz = 0;
                uxW[cell] = ux * scale;
                uyW[cell] = uy * scale;
                uzW[cell] = uz * scale;
                float rho = rhoPtr[cell];
                if (!std::isfinite(rho)) rho = 1.0f;
                float pPhys = (rho - 1.0f) * pFactor;
                if (!std::isfinite(pPhys)) { pBad++; pPhys = 0.0f; }
                pPtr[cell] = pPhys;
                if (pPhys < tPMin) tPMin = pPhys;
                if (pPhys > tPMax) tPMax = pPhys;
                if (doRes) {
                    float d = rho - prevRhoPtr[cell];
                    sumSq += (double)d * (double)d;
                    ++nSampled;
                    prevRhoPtr[cell] = rho;
                } else if ((int)prevRho.size() == total) {
                    prevRhoPtr[cell] = rho;
                }
            }
        }
        #ifdef _OPENMP
        #pragma omp critical
        {
            if (tPMin < pMin) pMin = tPMin;
            if (tPMax > pMax) pMax = tPMax;
        }
        }
        #else
        pMin = tPMin; pMax = tPMax;
        #endif
        pNanRef = pBad;
        pMinRef = (pMin <= pMax && std::isfinite(pMin)) ? pMin : 0.0f;
        pMaxRef = (pMin <= pMax && std::isfinite(pMax)) ? pMax : 0.0f;
        resRhoRef = (doRes && nSampled > 0) ? (float)std::sqrt(sumSq / (double)nSampled) : 0.0f;
        resURef = std::fabs(maxVelLBRef - prevMaxVelLB);
        lastResURef = resURef;
        prevMaxVelLB = maxVelLBRef;
        prevTotal = total;
        prevStep  = curStepRef;
    }

    auto t1 = std::chrono::high_resolution_clock::now();
    timeMsRef = std::chrono::duration<float, std::milli>(t1-t0).count();
}

// v1.29.0 — сколько ФИЗИЧЕСКИХ секунд занимает один шаг решётки.
// Формула та же, что и масштаб скорости внутри stepLBMCPU (velScale = flowSpeed /
// |u_LB|): в решёточных единицах c = Δx/Δt = 1, значит Δt_физ = Δx_физ / velScale.
// Это единственная «правильная» длительность шага явного LBM — уменьшить её можно
// только измельчением сетки, поэтому тактовый генератор считает шаги решётки по
// накопленному модельному времени, а не по кадрам.
float lbmLatticeDtWorld() {
    if (!lbmInitialized) return 0.0f;
    float dx = lbmCellSizeX;
    if (!std::isfinite(dx) || dx <= 0.0f) return 0.0f;
    float inUx, inUy, inUz;
    computeInletVelocityLB(inUx, inUy, inUz);
    float U0mag = std::sqrt(inUx*inUx + inUy*inUy + inUz*inUz);
    if (!std::isfinite(U0mag) || U0mag < 1e-6f) U0mag = 0.08f;
    float velScale = sanitizeVelScale(flowSpeed, U0mag);
    float dt = dx / velScale;
    if (!std::isfinite(dt) || dt <= 0.0f) return 0.0f;
    if (dt > 1.0f) dt = 1.0f;   // защита от вырожденной сетки: шаг не длиннее секунды
    return dt;
}

static void applyFieldBuffersToGlobals(LBMFieldState& st) {
    if (!st.valid) return;
    lbmRho.swap(st.rho);
    lbmUx.swap(st.ux);
    lbmUy.swap(st.uy);
    lbmUz.swap(st.uz);
    lbmUxWorld.swap(st.uxW);
    lbmUyWorld.swap(st.uyW);
    lbmUzWorld.swap(st.uzW);
    lbmPressure.swap(st.pressure);
    lbmVorticityMag.swap(st.vort);
    lbmQCriterion.swap(st.qCrit);
    lbmTKEField.swap(st.tkeField);
    lbmStrainMag.swap(st.strain);

    lbmCurrentStep      = st.step;
    lbmAvgRho           = st.avgRho;
    lbmAvgKineticEnergy = st.avgKE;
    lbmMaxVelocityLB    = st.maxVelLB;
    lbmMaxVelocityWorld = st.maxVelWorld;
    lbmTKE              = st.tke;
    lbmConvergence      = st.convergence;
    lbmConverged        = st.converged;
    lbmPressureMin      = st.pMin;
    lbmPressureMax      = st.pMax;
    lbmResidualRho      = st.resRho;
    lbmResidualU        = st.resU;
    lbmTimeMs           = st.timeMs;
    s_maxNuTRatio       = st.maxNuTRatio;
    s_lastEnstrophy     = st.lastEnstrophy;
    s_lastResidualU     = st.lastResidualU;
    lbmNegativePops     = st.negPops;
    lbmBadPops          = st.badPops;
    lbmRhoOutOfRange    = st.rhoOut;
    lbmRhoNonFinite     = st.rhoNan;
    lbmULimited         = st.uLim;
    lbmPressureNonFinite= st.pNan;
    s_cachedCVValid     = st.cvValid;
    s_cachedCVForceN    = st.cvForceN;
    s_memValid          = st.memValid;
    s_memForceLB        = st.memForceLB;
    s_memMomentLB       = st.memMomentLB;
}

static void captureGlobalsToFieldBuffers(LBMFieldState& st) {
    st.rho = lbmRho;
    st.ux = lbmUx;
    st.uy = lbmUy;
    st.uz = lbmUz;
    st.uxW = lbmUxWorld;
    st.uyW = lbmUyWorld;
    st.uzW = lbmUzWorld;
    st.pressure = lbmPressure;
    st.vort = lbmVorticityMag;
    st.qCrit = lbmQCriterion;
    st.tkeField = lbmTKEField;
    st.strain = lbmStrainMag;
    st.prevRho.clear();
    st.prevTotal = -1;
    st.prevStep = -1;
    st.prevKinetic = lbmAvgKineticEnergy;
    st.prevMaxVelLB = lbmMaxVelocityLB;

    st.step = lbmCurrentStep;
    st.avgRho = lbmAvgRho;
    st.avgKE = lbmAvgKineticEnergy;
    st.maxVelLB = lbmMaxVelocityLB;
    st.maxVelWorld = lbmMaxVelocityWorld;
    st.tke = lbmTKE;
    st.convergence = lbmConvergence;
    st.converged = lbmConverged;
    st.pMin = lbmPressureMin;
    st.pMax = lbmPressureMax;
    st.resRho = lbmResidualRho;
    st.resU = lbmResidualU;
    st.timeMs = lbmTimeMs;
    st.maxNuTRatio = s_maxNuTRatio;
    st.lastEnstrophy = s_lastEnstrophy;
    st.lastResidualU = s_lastResidualU;
    st.negPops = lbmNegativePops;
    st.badPops = lbmBadPops;
    st.rhoOut = lbmRhoOutOfRange;
    st.rhoNan = lbmRhoNonFinite;
    st.uLim = lbmULimited;
    st.pNan = lbmPressureNonFinite;
    st.cvValid = s_cachedCVValid;
    st.cvForceN = s_cachedCVForceN;
    st.memValid = s_memValid;
    st.memForceLB = s_memForceLB;
    st.memMomentLB = s_memMomentLB;
    st.valid = true;
}

bool lbmIsAsyncWorkerRunning() {
    return s_asyncRunning.load();
}

void lbmStopAsyncWorker() {
    if (s_asyncThread.joinable()) {
        {
            std::lock_guard<std::mutex> lk(s_asyncMtx);
            s_asyncStop.store(true);
        }
        s_asyncCV.notify_all();
        s_asyncThread.join();
    }
    s_asyncRunning.store(false);
    s_asyncStop.store(false);
    if (s_workerState.valid) {
        applyFieldBuffersToGlobals(s_workerState);
        s_workerState = LBMFieldState{};
    }
    {
        std::lock_guard<std::mutex> lk(s_snapMtx);
        s_readySnap = LBMFieldState{};
        s_recycleSnap = LBMFieldState{};
    }
    s_asyncPendingSteps = 0;
}

static void lbmStartAsyncWorkerIfNeeded() {
    if (s_asyncThread.joinable()) return;
    if (!lbmInitialized) return;
    captureGlobalsToFieldBuffers(s_workerState);
    s_asyncStop.store(false);
    s_asyncRunning.store(true);
    s_asyncThread = std::thread([]() {
        float wEmaMs = 15.0f;
        while (true) {
            int n = 0;
            {
                std::unique_lock<std::mutex> lk(s_asyncMtx);
                s_asyncCV.wait(lk, [&]() {
                    return s_asyncStop.load() || s_asyncPendingSteps > 0;
                });
                if (s_asyncStop.load()) break;
                const int maxChunk = std::max(1, std::min(8, (int)(40.0f / std::max(1.0f, wEmaMs))));
                n = std::min(s_asyncPendingSteps, maxChunk);
                if (n < 1) n = 1;
                s_asyncPendingSteps -= n;
            }
            const int prevStep = s_workerState.step;
            stepLBMCPUImpl(n, true, &s_workerState);
            if (n > 0 && std::isfinite(s_workerState.timeMs) && s_workerState.timeMs > 0.0f) {
                const float msPerStep = s_workerState.timeMs / (float)n;
                wEmaMs = 0.7f * wEmaMs + 0.3f * msPerStep;
            }
            if ((s_workerState.step / 15) != (prevStep / 15)) {
                computeLBMVorticityAndQImpl(&s_workerState);
            }
            s_workerState.cvValid = computeControlVolumeForceWorldFrom(
                s_workerState.rho, s_workerState.ux, s_workerState.uy, s_workerState.uz,
                s_workerState.step, s_workerState.avgRho, &s_workerState.cvForceN);
            s_workerState.valid = true;

            LBMFieldState snap;
            {
                std::lock_guard<std::mutex> lk(s_snapMtx);
                if (s_recycleSnap.valid || !s_recycleSnap.rho.empty()) {
                    std::swap(snap, s_recycleSnap);
                }
            }
            snap.rho = s_workerState.rho;
            snap.ux = s_workerState.ux;
            snap.uy = s_workerState.uy;
            snap.uz = s_workerState.uz;
            snap.uxW = s_workerState.uxW;
            snap.uyW = s_workerState.uyW;
            snap.uzW = s_workerState.uzW;
            snap.pressure = s_workerState.pressure;
            snap.vort = s_workerState.vort;
            snap.qCrit = s_workerState.qCrit;
            snap.tkeField = s_workerState.tkeField;
            snap.strain = s_workerState.strain;
            snap.step = s_workerState.step;
            snap.avgRho = s_workerState.avgRho;
            snap.avgKE = s_workerState.avgKE;
            snap.maxVelLB = s_workerState.maxVelLB;
            snap.maxVelWorld = s_workerState.maxVelWorld;
            snap.tke = s_workerState.tke;
            snap.convergence = s_workerState.convergence;
            snap.converged = s_workerState.converged;
            snap.pMin = s_workerState.pMin;
            snap.pMax = s_workerState.pMax;
            snap.resRho = s_workerState.resRho;
            snap.resU = s_workerState.resU;
            snap.timeMs = s_workerState.timeMs;
            snap.maxNuTRatio = s_workerState.maxNuTRatio;
            snap.lastEnstrophy = s_workerState.lastEnstrophy;
            snap.lastResidualU = s_workerState.lastResidualU;
            snap.negPops = s_workerState.negPops;
            snap.badPops = s_workerState.badPops;
            snap.rhoOut = s_workerState.rhoOut;
            snap.rhoNan = s_workerState.rhoNan;
            snap.uLim = s_workerState.uLim;
            snap.pNan = s_workerState.pNan;
            snap.cvValid = s_workerState.cvValid;
            snap.cvForceN = s_workerState.cvForceN;
            snap.memValid = s_workerState.memValid;
            snap.memForceLB = s_workerState.memForceLB;
            snap.memMomentLB = s_workerState.memMomentLB;
            snap.valid = true;
            {
                std::lock_guard<std::mutex> lk(s_snapMtx);
                std::swap(s_readySnap, snap);
            }
        }
        s_asyncRunning.store(false);
    });
}

void updateLBM(float deltaTime, int forceSteps) {
    if (!lbmParams.enabled) {
        if (s_asyncThread.joinable()) lbmStopAsyncWorker();
        return;
    }
    if (!lbmInitialized) { initLBM(); return; }

    // Синхронизируем готовый снимок от фонового потока LBM (O(1) swap, < 0.01 мс)
    if (s_asyncThread.joinable()) {
        LBMFieldState snap;
        {
            std::lock_guard<std::mutex> lk(s_snapMtx);
            if (s_readySnap.valid) std::swap(snap, s_readySnap);
        }
        if (snap.valid) {
            applyFieldBuffersToGlobals(snap);
            if (lbmParams.autoStopOnCd) lbmEvaluateAutoStopCd();
            snap.valid = false;
            std::lock_guard<std::mutex> lk(s_snapMtx);
            std::swap(s_recycleSnap, snap);
        }
    }

    // Проверяем изменение геометрии, земли или параметров потока — живая реакция без ручного сброса
    {
        const bool haveBody = !(g_voxelData.empty() || g_voxNx <= 0 || g_voxNy <= 0 || g_voxNz <= 0);
        bool changed = false;
        if (haveBody != sHasBody) {
            changed = true;
        } else if (haveBody) {
            changed = sBodyN[0] != g_voxNx || sBodyN[1] != g_voxNy || sBodyN[2] != g_voxNz ||
                      std::fabs(sBodyMin[0] - g_voxMinX) > 1e-4f ||
                      std::fabs(sBodyMin[1] - g_voxMinY) > 1e-4f ||
                      std::fabs(sBodyMin[2] - g_voxMinZ) > 1e-4f ||
                      std::fabs(sBodyMax[0] - g_voxMaxX) > 1e-4f ||
                      std::fabs(sBodyMax[1] - g_voxMaxY) > 1e-4f ||
                      std::fabs(sBodyMax[2] - g_voxMaxZ) > 1e-4f;
        }
        const bool groundChanged = (sInitGroundEn != aeroGroundEffect) ||
                                   (std::fabs(sInitGroundH - aeroGroundHeight) > 1e-4f) ||
                                   (sInitUseGround != lbmParams.useGround) ||
                                   (std::fabs(sInitGroundHeight - lbmParams.groundHeight) > 1e-4f);
        int curAx, curSgn;
        glm::vec3 curFd;
        computeFlowAxis(curAx, curSgn, curFd);
        const float speedTol = std::max(0.15f, 0.025f * std::max(flowSpeed, sInitFlowSpeed));
        const bool flowChanged = (curAx != sInitFlowAxis) ||
                                 (curSgn != sInitFlowSign) ||
                                 (std::fabs(flowAzimuth - sInitAz) > 2.0f) ||
                                 (std::fabs(flowElevation - sInitEl) > 2.0f) ||
                                 (std::fabs(flowSpeed - sInitFlowSpeed) > speedTol) ||
                                 (std::fabs(airDensity - sInitAirDensity) > 1e-4f);
        if (changed || groundChanged || flowChanged) {
            if (changed) {
                std::cout << "[LBM] Voxel grid changed, reinit" << std::endl;
                DBG_PHYS("LBM: воксельная сетка изменилась (%dx%dx%d -> %dx%dx%d), переустановка решателя",
                         sBodyN[0], sBodyN[1], sBodyN[2], g_voxNx, g_voxNy, g_voxNz);
            } else {
                DBG_PHYS("LBM: изменились параметры потока/земли (V=%.2f, az=%.1f, el=%.1f, ground=%d), переинициализация",
                         flowSpeed, flowAzimuth, flowElevation, (aeroGroundEffect || lbmParams.useGround) ? 1 : 0);
            }
            initLBM();
            return;
        }
    }

    int steps;
    if (forceSteps >= 0) {
        steps = forceSteps;
        if (steps > 64) steps = 64;
    } else {
        steps = lbmParams.stepsPerFrame;
        if (steps <= 0) steps = 1;
        if (steps > 50) steps = 50;
        if (deltaTime > 0.02f) steps = std::min(steps*2, 50);
    }

    const bool useAsync = aeroAsyncLBM && !thermalParams.enabled && !g_isLiteMode;
    if (!useAsync && s_asyncThread.joinable()) {
        lbmStopAsyncWorker();
    }
    if (steps <= 0) return;

    if (useAsync) {
        // Если пользователь поменял настройки оператора LBM на лету — безопасно синхронизируем их
        static LBMParams s_lastAsyncCfg{};
        static bool s_hasLastAsyncCfg = false;
        if (s_asyncThread.joinable() && s_hasLastAsyncCfg &&
            std::memcmp(&s_lastAsyncCfg, &lbmParams, sizeof(LBMParams)) != 0) {
            lbmStopAsyncWorker();
        }
        s_lastAsyncCfg = lbmParams;
        s_hasLastAsyncCfg = true;

        lbmStartAsyncWorkerIfNeeded();
        {
            std::lock_guard<std::mutex> lk(s_asyncMtx);
            s_asyncPendingSteps = std::min(48, s_asyncPendingSteps + steps);
        }
        s_asyncCV.notify_one();
        return;
    }

    static float s_emaMsPerStep = -1.0f;
    static unsigned int s_pacedInitStamp = 0;
    const unsigned int curStamp = ((unsigned int)lbmNx * 73856093u) ^
                                  ((unsigned int)lbmNy * 19349663u) ^
                                  ((unsigned int)lbmNz * 83492791u);
    if (lbmCurrentStep == 0 || s_pacedInitStamp != curStamp) {
        s_emaMsPerStep = -1.0f;
        s_pacedInitStamp = curStamp;
    }
    if (steps > 1) {
        if (s_emaMsPerStep <= 0.0f) {
            steps = 1;
        } else {
            constexpr float kInteractiveLbmBudgetMs = 28.0f;
            int maxByBudget = (int)(kInteractiveLbmBudgetMs / s_emaMsPerStep);
            if (maxByBudget < 1) maxByBudget = 1;
            if (steps > maxByBudget) steps = maxByBudget;
        }
    }

    const int prevStep = lbmCurrentStep;
    stepLBMCPU(steps);
    if (steps > 0 && std::isfinite(lbmTimeMs) && lbmTimeMs >= 0.0f) {
        const float msPerStep = lbmTimeMs / (float)steps;
        s_emaMsPerStep = (s_emaMsPerStep <= 0.0f) ? msPerStep : (0.7f * s_emaMsPerStep + 0.3f * msPerStep);
    }
    if ((lbmCurrentStep / 30) != (prevStep / 30)) computeLBMVorticityAndQ();
    if (lbmParams.autoStopOnCd) lbmEvaluateAutoStopCd();
}

bool lbmEvaluateAutoStopCd() {
    if (!lbmInitialized || lbmCurrentStep < 80) return false;
    glm::vec3 fN(0.0f);
    if (!lbmControlVolumeForceWorld(&fN)) return false;
    const float rhoPhys = (std::isfinite(airDensity) && airDensity > 0.01f) ? airDensity : 1.225f;
    const float vInf = (std::isfinite(flowSpeed) && flowSpeed > 0.01f) ? flowSpeed : 1.0f;
    const float refA = (std::isfinite(aeroRefArea) && aeroRefArea > 1e-6f) ? aeroRefArea : 1.0f;
    const float q = 0.5f * rhoPhys * vInf * vInf * refA;
    if (!(q > 1e-9f)) return false;

    int ax, sgn;
    glm::vec3 fd;
    computeFlowAxis(ax, sgn, fd);
    const float dragN = glm::dot(fN, fd);
    const float cd = dragN / q;
    if (!std::isfinite(cd)) return false;

    if (!s_autoStopHasPrev) {
        s_autoStopPrevCd = cd;
        s_autoStopHasPrev = true;
        s_autoStopStableTicks = 0;
        lbmCdLastDelta = 1.0f;
        return false;
    }
    const float delta = std::fabs(cd - s_autoStopPrevCd);
    s_autoStopPrevCd = cd;
    lbmCdLastDelta = delta;

    const float tol = std::max(1e-7f, lbmParams.autoStopCdTol);
    if (delta <= tol) {
        s_autoStopStableTicks++;
    } else {
        s_autoStopStableTicks = 0;
    }
    const int needTicks = std::max(3, lbmParams.autoStopCdWindow);
    if (s_autoStopStableTicks >= needTicks) {
        lbmCdConverged = true;
        lbmConverged = true;
        lbmParams.enabled = false;
        DBG_PHYS("LBM авто-стоп: Cd=%.4f стабилизировался (|dCd|=%.2e <= %.2e на %d отсчётах)",
                 cd, delta, tol, s_autoStopStableTicks);
        return true;
    }
    return false;
}

// v1.11.0: улучшенная трилинейная интерполяция — учитывает только жидкие ячейки
glm::vec3 getLBMVelocityLB(const glm::vec3& worldPos) {
    if (!lbmInitialized) return glm::vec3(0);
    if (!std::isfinite(worldPos.x)) return glm::vec3(0);
    float fx = (worldPos.x - lbmMinX) / lbmCellSizeX;
    float fy = (worldPos.y - lbmMinY) / lbmCellSizeY;
    float fz = (worldPos.z - lbmMinZ) / lbmCellSizeZ;
    int ix = (int)std::floor(fx);
    int iy = (int)std::floor(fy);
    int iz = (int)std::floor(fz);
    float tx = fx - (float)ix, ty = fy - (float)iy, tz = fz - (float)iz;
    tx = glm::clamp(tx, 0.0f, 1.0f);
    ty = glm::clamp(ty, 0.0f, 1.0f);
    tz = glm::clamp(tz, 0.0f, 1.0f);
    if (ix < 0 || ix >= lbmNx-1 || iy < 0 || iy >= lbmNy-1 || iz < 0 || iz >= lbmNz-1) return glm::vec3(0);
    const float* uxPtr = lbmUx.data();
    const float* uyPtr = lbmUy.data();
    const float* uzPtr = lbmUz.data();
    const char* solidPtr = lbmIsSolid.data();
    const char* groundPtr = lbmIsGround.data();

    // Собираем только жидкие ячейки, игнорируем твердые
    struct Sample { glm::vec3 v; float w; };
    Sample samples[8];
    int validCount = 0;
    float totalW = 0.0f;

    auto tryFetch = [&](int x,int y,int z, float weight) {
        if (x<0||x>=lbmNx||y<0||y>=lbmNy||z<0||z>=lbmNz) return;
        int cell = (z*lbmNy + y)*lbmNx + x;
        if (cell < 0 || cell >= (int)lbmIsSolid.size()) return;
        if (solidPtr[cell] || groundPtr[cell]) return; // пропускаем твердые
        glm::vec3 vv(uxPtr[cell], uyPtr[cell], uzPtr[cell]);
        if (!std::isfinite(vv.x)) return;
        samples[validCount].v = vv;
        samples[validCount].w = weight;
        totalW += weight;
        validCount++;
    };

    float w000 = (1-tx)*(1-ty)*(1-tz);
    float w100 = tx*(1-ty)*(1-tz);
    float w010 = (1-tx)*ty*(1-tz);
    float w110 = tx*ty*(1-tz);
    float w001 = (1-tx)*(1-ty)*tz;
    float w101 = tx*(1-ty)*tz;
    float w011 = (1-tx)*ty*tz;
    float w111 = tx*ty*tz;

    tryFetch(ix,iy,iz,w000);
    tryFetch(ix+1,iy,iz,w100);
    tryFetch(ix,iy+1,iz,w010);
    tryFetch(ix+1,iy+1,iz,w110);
    tryFetch(ix,iy,iz+1,w001);
    tryFetch(ix+1,iy,iz+1,w101);
    tryFetch(ix,iy+1,iz+1,w011);
    tryFetch(ix+1,iy+1,iz+1,w111);

    if (validCount == 0) return glm::vec3(0); // все твердые — no-slip
    if (totalW < 1e-6f) return samples[0].v;

    glm::vec3 result(0);
    for (int i=0;i<validCount;++i) result += samples[i].v * (samples[i].w / totalW);
    return std::isfinite(result.x) ? result : glm::vec3(0);
}

glm::vec3 getLBMVelocityWorld(const glm::vec3& worldPos) {
    const glm::vec3 vFree(flowParams.vx, flowParams.vy, flowParams.vz);
    if (!lbmInitialized) return vFree;
    if (!std::isfinite(worldPos.x) || !std::isfinite(worldPos.y) || !std::isfinite(worldPos.z)) return vFree;

    const float pad = 2.0f * std::max({lbmCellSizeX, lbmCellSizeY, lbmCellSizeZ, 1e-6f});
    const glm::vec3 clamped(
        glm::clamp(worldPos.x, lbmMinX, lbmMaxX),
        glm::clamp(worldPos.y, lbmMinY, lbmMaxY),
        glm::clamp(worldPos.z, lbmMinZ, lbmMaxZ));
    const float distOut = glm::length(worldPos - clamped);
    if (distOut >= pad) return vFree;

    // Проверка на твердое тело — возвращаем 0, а не freestream*0.1
    if (distOut == 0.0f && isLBMSolidWorld(clamped)) return glm::vec3(0.0f);

    glm::vec3 vLB = getLBMVelocityLB(clamped);
    float mag2 = vLB.x*vLB.x + vLB.y*vLB.y + vLB.z*vLB.z;
    glm::vec3 vWorld(0.0f);
    if (mag2 >= 1e-12f) {
        float inUx, inUy, inUz;
        computeInletVelocityLB(inUx, inUy, inUz);
        float U0mag = std::sqrt(inUx*inUx + inUy*inUy + inUz*inUz);
        if (!std::isfinite(U0mag) || U0mag < 1e-6f) U0mag = 0.08f;
        float scale = sanitizeVelScale(flowSpeed, U0mag);
        vWorld = vLB * scale;
        if (!std::isfinite(vWorld.x)) vWorld = vFree;
        float maxV = flowSpeed * 2.0f; // ограничим 2*Vinf
        float mag = glm::length(vWorld);
        if (mag > maxV) vWorld *= maxV / mag;
    }

    if (distOut > 0.0f) {
        float t = distOut / pad;
        t = t * t * (3.0f - 2.0f * t);
        return glm::mix(vWorld, vFree, t);
    }
    return vWorld;
}

// =====================================================
// v1.26.0 — единый трилинейный сэмплер скалярных полей решётки.
//
// Раньше каждый аксессор считал индекс как (int)fx. Для fx = -0.4 это 0, а не -1:
// точка чуть вне расчётной области читала ячейку у её края и получала «почти
// правильные» значения, а сама карта была ступенчатой (ближайшая ячейка вместо
// интерполяции). Теперь: floor, трилинейная интерполяция, твёрдые ячейки
// исключаются с перенормировкой весов — как уже делалось для скорости.
// =====================================================
static bool sampleFieldTrilinear(const std::vector<float>& field,
                                 const glm::vec3& worldPos,
                                 bool skipSolid, float* out) {
    if (!out) return false;
    *out = 0.0f;
    if (!lbmInitialized || field.empty()) return false;
    if (!std::isfinite(worldPos.x) || !std::isfinite(worldPos.y) || !std::isfinite(worldPos.z))
        return false;
    if (lbmCellSizeX < 1e-9f || lbmCellSizeY < 1e-9f || lbmCellSizeZ < 1e-9f) return false;
    if (lbmNx < 2 || lbmNy < 2 || lbmNz < 2) return false;

    float fx = (worldPos.x - lbmMinX) / lbmCellSizeX;
    float fy = (worldPos.y - lbmMinY) / lbmCellSizeY;
    float fz = (worldPos.z - lbmMinZ) / lbmCellSizeZ;
    int ix = (int)std::floor(fx);
    int iy = (int)std::floor(fy);
    int iz = (int)std::floor(fz);
    if (ix < 0 || iy < 0 || iz < 0) return false;
    if (ix > lbmNx - 2 || iy > lbmNy - 2 || iz > lbmNz - 2) return false;

    float tx = glm::clamp(fx - (float)ix, 0.0f, 1.0f);
    float ty = glm::clamp(fy - (float)iy, 0.0f, 1.0f);
    float tz = glm::clamp(fz - (float)iz, 0.0f, 1.0f);
    const float wx[2] = { 1.0f - tx, tx };
    const float wy[2] = { 1.0f - ty, ty };
    const float wz[2] = { 1.0f - tz, tz };

    const int total = lbmNx * lbmNy * lbmNz;
    if ((int)field.size() < total) return false;
    const bool checkSolid = skipSolid && (int)lbmIsSolid.size() >= total &&
                            (int)lbmIsGround.size() >= total;

    float acc = 0.0f, wsum = 0.0f;
    for (int dz = 0; dz <= 1; ++dz) {
        for (int dy = 0; dy <= 1; ++dy) {
            for (int dx = 0; dx <= 1; ++dx) {
                int cell = ((iz + dz) * lbmNy + (iy + dy)) * lbmNx + (ix + dx);
                if (cell < 0 || cell >= total) continue;
                if (checkSolid && (lbmIsSolid[cell] || lbmIsGround[cell])) continue;
                float v = field[cell];
                if (!std::isfinite(v)) continue;
                float w = wx[dx] * wy[dy] * wz[dz];
                acc += v * w;
                wsum += w;
            }
        }
    }
    if (wsum < 1e-6f) return false;
    acc /= wsum;
    if (!std::isfinite(acc)) return false;
    *out = acc;
    return true;
}

// Давление (Па, избыточное) с трилинейной интерполяцией. Checked-вариант
// сообщает, были ли данные: это позволяет карте давления и таймлапсу отличать
// «ноль по физике» от «точки вне расчётной области».
bool getLBMPressureWorldChecked(const glm::vec3& worldPos, float* outPa) {
    return sampleFieldTrilinear(lbmPressure, worldPos, true, outPa);
}

float getLBMPressureWorld(const glm::vec3& worldPos) {
    float pa = 0.0f;
    if (getLBMPressureWorldChecked(worldPos, &pa)) return pa;
    return 0.0f;
}

float getLBMDensityWorld(const glm::vec3& worldPos) {
    float rho = 1.0f;
    if (sampleFieldTrilinear(lbmRho, worldPos, true, &rho)) return glm::clamp(rho, 0.8f, 1.2f);
    return 1.0f;
}

bool isLBMSolidWorld(const glm::vec3& worldPos) {
    if (!lbmInitialized) return false;
    if (!std::isfinite(worldPos.x) || !std::isfinite(worldPos.y) || !std::isfinite(worldPos.z))
        return false;
    if (lbmCellSizeX < 1e-9f || lbmCellSizeY < 1e-9f || lbmCellSizeZ < 1e-9f) return false;
    float fx = (worldPos.x - lbmMinX) / lbmCellSizeX;
    float fy = (worldPos.y - lbmMinY) / lbmCellSizeY;
    float fz = (worldPos.z - lbmMinZ) / lbmCellSizeZ;
    // маска твёрдого тела интерполируется nearest, но индекс обязан быть floor:
    // при (int)(-0.4) = 0 точка слева от области попадала в ячейку у её края
    int ix = (int)std::floor(fx), iy = (int)std::floor(fy), iz = (int)std::floor(fz);
    if (ix < 0 || ix >= lbmNx || iy < 0 || iy >= lbmNy || iz < 0 || iz >= lbmNz) return false;
    int cell = (iz*lbmNy + iy)*lbmNx + ix;
    if (cell < 0 || cell >= (int)lbmIsSolid.size()) return false;
    return lbmIsSolid[cell] != 0 || lbmIsGround[cell] != 0;
}

float getLBMVorticityWorld(const glm::vec3& worldPos) {
    if (!lbmInitialized || lbmVorticityMag.empty()) return 0.0f;
    float v = 0.0f;
    if (sampleFieldTrilinear(lbmVorticityMag, worldPos, true, &v)) return v;
    return 0.0f;
}

float getLBMQWorld(const glm::vec3& worldPos) {
    if (!lbmInitialized || lbmQCriterion.empty()) return 0.0f;
    float v = 0.0f;
    if (sampleFieldTrilinear(lbmQCriterion, worldPos, true, &v)) return v;
    return 0.0f;
}

float getLBMTKEWorld(const glm::vec3& worldPos) {
    if (!lbmInitialized || lbmTKEField.empty()) return 0.0f;
    float v = 0.0f;
    if (sampleFieldTrilinear(lbmTKEField, worldPos, true, &v)) return v;
    return 0.0f;
}

float getLBMVelocityMagWorld(const glm::vec3& worldPos) {
    glm::vec3 v = getLBMVelocityWorld(worldPos);
    float m = glm::length(v);
    return std::isfinite(m) ? m : 0.0f;
}

float getLBMStrainWorld(const glm::vec3& worldPos) {
    if (!lbmInitialized || lbmStrainMag.empty()) return 0.0f;
    float v = 0.0f;
    if (sampleFieldTrilinear(lbmStrainMag, worldPos, true, &v)) return v;
    return 0.0f;
}

void computeLBMVorticityAndQ() {
    computeLBMVorticityAndQImpl(nullptr);
}

static void computeLBMVorticityAndQImpl(LBMFieldState* st) {
    if (!lbmInitialized) return;
    int total = lbmNx * lbmNy * lbmNz;
    if (total <= 0) return;
    const int Nx = lbmNx, Ny = lbmNy, Nz = lbmNz;
    const float* uxW = (st ? st->uxW : lbmUxWorld).data();
    const float* uyW = (st ? st->uyW : lbmUyWorld).data();
    const float* uzW = (st ? st->uzW : lbmUzWorld).data();
    float* vortPtr   = (st ? st->vort     : lbmVorticityMag).data();
    float* qPtr      = (st ? st->qCrit    : lbmQCriterion).data();
    float* strainPtr = (st ? st->strain   : lbmStrainMag).data();
    // ИСПРАВЛЕНО: здесь брался ещё и float* tkePtr = lbmTKEField.data(), и в конце
    // цикла постобработка писала в него
    //     tke = 0.5f*vortMag*vortMag*0.01f + S2*0.005f;   if (tke > 10) tke = 10;
    // то есть ПЕРЕЗАПИСЫВАЛА подсеточную TKE, которую честно считает решатель
    // (модель Смагоринского, м2/с2), эвристикой от вихря и тензора скоростей
    // деформации. Единицы у них разные: |ω| и S — это 1/с и 1/с2, коэффициенты
    // 0.01 и 0.005 подобраны произвольно, потолок 10 м2/с2 отрезал реальную
    // турбулентность, а вызов каждые 30 шагов подменял поле между кадрами.
    // Постобработка теперь отвечает только за свои производные (вихрь, Q,
    // деформация) и поле TKE не трогает: смысл и единицы — в комментарии lbm.h.
    const char* solidPtr = lbmIsSolid.data();
    const char* groundPtr = lbmIsGround.data();
    float csx = lbmCellSizeX, csy = lbmCellSizeY, csz = lbmCellSizeZ;
    if (csx < 1e-6f) csx = 0.1f;
    if (csy < 1e-6f) csy = 0.1f;
    if (csz < 1e-6f) csz = 0.1f;
    float invCsx = 1.0f / csx, invCsy = 1.0f / csy, invCsz = 1.0f / csz;

    #ifdef _OPENMP
    #pragma omp parallel for collapse(2) schedule(static)
    #endif
    for (int z = 1; z < Nz-1; ++z) {
        for (int y = 1; y < Ny-1; ++y) {
            const int rowBase = (z*Ny + y)*Nx;
            const int strideY = Nx;
            const int strideZ = Nx * Ny;
            for (int x = 1; x < Nx-1; ++x) {
                const int cell = rowBase + x;
                if (solidPtr[cell] || groundPtr[cell]) { vortPtr[cell]=0; qPtr[cell]=0; continue; }

                const int xm = cell-1, xp = cell+1;
                const int ym = cell-strideY, yp = cell+strideY;
                const int zm = cell-strideZ, zp = cell+strideZ;

                float dux_dx = (uxW[xp] - uxW[xm]) * 0.5f * invCsx;
                float dux_dy = (uxW[yp] - uxW[ym]) * 0.5f * invCsy;
                float dux_dz = (uxW[zp] - uxW[zm]) * 0.5f * invCsz;
                float duy_dx = (uyW[xp] - uyW[xm]) * 0.5f * invCsx;
                float duy_dy = (uyW[yp] - uyW[ym]) * 0.5f * invCsy;
                float duy_dz = (uyW[zp] - uyW[zm]) * 0.5f * invCsz;
                float duz_dx = (uzW[xp] - uzW[xm]) * 0.5f * invCsx;
                float duz_dy = (uzW[yp] - uzW[ym]) * 0.5f * invCsy;
                float duz_dz = (uzW[zp] - uzW[zm]) * 0.5f * invCsz;

                if (!std::isfinite(dux_dx)) { vortPtr[cell]=0; qPtr[cell]=0; continue; }

                float wx = duz_dy - duy_dz;
                float wy = dux_dz - duz_dx;
                float wz = duy_dx - dux_dy;
                float vortMag = std::sqrt(wx*wx + wy*wy + wz*wz);
                if (!std::isfinite(vortMag)) vortMag = 0;
                if (vortMag > 1000.0f) vortMag = 1000.0f;
                vortPtr[cell] = vortMag;

                float Sxx = dux_dx, Syy = duy_dy, Szz = duz_dz;
                float Sxy = 0.5f*(dux_dy + duy_dx);
                float Sxz = 0.5f*(dux_dz + duz_dx);
                float Syz = 0.5f*(duy_dz + duz_dy);
                float Oxy = 0.5f*(dux_dy - duy_dx);
                float Oxz = 0.5f*(dux_dz - duz_dx);
                float Oyz = 0.5f*(duy_dz - duz_dy);

                float S2 = Sxx*Sxx + Syy*Syy + Szz*Szz + 2.0f*(Sxy*Sxy + Sxz*Sxz + Syz*Syz);
                float O2 = 2.0f*(Oxy*Oxy + Oxz*Oxz + Oyz*Oyz);
                float Q = 0.5f*(O2 - S2);
                if (!std::isfinite(Q)) Q = 0;
                if (Q > 1e6f) Q = 1e6f;
                if (Q < -1e6f) Q = -1e6f;
                qPtr[cell] = Q;
                float strain = std::sqrt(2.0f*S2);
                if (!std::isfinite(strain)) strain = 0;
                strainPtr[cell] = strain;
                // TKE здесь намеренно не считается: см. комментарий выше.
            }
        }
    }
}

float computeLBMRe() {
    // v1.27.0 — вязкость по Сазерленду, как в forces.cpp и flow_field.cpp.
    // Здесь была зашита константа 1.81e-5 (воздух при ~293 K), а результат
    // перезаписывал aeroReNumber, поэтому на высоте, где температура и плотность
    // другие, число Рейнольдса в панели и в CSV не совпадало с тем, по которому
    // считались коэффициенты трения.
    // Та же формула, что и в initLBM: airSutherlandViscosity() принимает кельвины.
    float mu = airSutherlandViscosity(airTemperature);
    float L = maxDim;
    if (L < 1e-6f) L = 1.0f;
    float Re = airDensity * flowSpeed * L / mu;
    if (!std::isfinite(Re)) Re = aeroReNumber;
    if (Re > 1e9f) Re = 1e9f;
    return Re;
}

float computeLBMRefArea() {
    if (aeroAutoRefArea) {
        // v1.11.0: проекционная площадь на плоскость перпендикулярную потоку
        float az = glm::radians(flowAzimuth);
        float el = glm::radians(flowElevation);
        float ce = cosf(el), se = sinf(el);
        float ca = cosf(az), sa = sinf(az);
        glm::vec3 flowDir(ce*ca, se, ce*sa);
        float len = glm::length(flowDir);
        if (len > 1e-6f) flowDir /= len;
        else flowDir = glm::vec3(1,0,0);

        // Если есть треугольники — считаем проекцию
        if (g_vertices.size() >= 9) {
            float projArea = 0.0f;
            int triCount = (int)(g_vertices.size() / 9);
            float* vertPtr = g_vertices.data();
            for (int ti=0; ti<triCount; ++ti) {
                int i = ti*9;
                if (i+8 >= (int)g_vertices.size()) continue;
                glm::vec3 v0(vertPtr[i], vertPtr[i+1], vertPtr[i+2]);
                glm::vec3 v1(vertPtr[i+3], vertPtr[i+4], vertPtr[i+5]);
                glm::vec3 v2(vertPtr[i+6], vertPtr[i+7], vertPtr[i+8]);
                glm::vec3 cr = glm::cross(v1-v0, v2-v0);
                float area = 0.5f * glm::length(cr);
                if (!std::isfinite(area) || area < 1e-12f) continue;
                glm::vec3 n = glm::normalize(cr);
                // Проекция на направление потока — только передняя часть
                float dot = fabsf(glm::dot(n, flowDir));
                // Для замкнутого тела фронтальная площадь = 0.5 * sum(area*|dot|)
                projArea += area * dot;
            }
            float frontal = projArea * 0.5f;
            if (std::isfinite(frontal) && frontal > 1e-6f && frontal < 1e6f) {
                return frontal;
            }
        }

        // Fallback — bbox проекция
        float sizeY = maxBB.y - minBB.y;
        float sizeZ = maxBB.z - minBB.z;
        float sizeX = maxBB.x - minBB.x;
        if (!std::isfinite(sizeY) || sizeY < 0.01f) sizeY = maxDim;
        if (!std::isfinite(sizeZ) || sizeZ < 0.01f) sizeZ = maxDim;
        if (!std::isfinite(sizeX) || sizeX < 0.01f) sizeX = maxDim;
        // Проекция bbox на плоскость перпендикулярную потоку — упрощенно
        float area = (fabsf(flowDir.x)*sizeY*sizeZ + fabsf(flowDir.y)*sizeX*sizeZ + fabsf(flowDir.z)*sizeX*sizeY);
        if (!std::isfinite(area) || area < 1e-6f) area = maxDim*maxDim*0.5f;
        return area;
    }
    if (!std::isfinite(aeroRefArea) || aeroRefArea < 1e-6f) return 1.0f;
    return aeroRefArea;
}

// =====================================================
// v1.35.0 — СИЛА НА ТЕЛО ПО БАЛАНСУ ИМПУЛЬСА В КОНТРОЛЬНОМ ОБЪЁМЕ
//
// Зачем именно так. Прямолинейный метод обмена импульсом (Σ 2 f_q c_q по
// граничным связям) в этой схеме дал Cd в 10 раз больше баланса импульса:
// у ступенчатой поверхности сфера имеет тысячи «диагональных» связей, и сумма
// по ним не сходится к силе. Поэтому сила считается по закону сохранения:
// для стационарного обтекания
//     F_x = -∮ (ρ u_x u_n + p n_x) dA
// по замкнутой поверхности вокруг тела (p = cs² (ρ - 1), решёточные единицы).
// Это не эмпирика и не подгонка: тот же интеграл, что в аэродинамическом
// эксперименте по измерению профиля импульса в следе.
//
// ВАЖНО: метод требует установившегося течения (нестационарные члены не
// учитываются) и того, чтобы контрольная поверхность не пересекала тело.
// Он используется для валидации; в интерфейсе сила по-прежнему берётся из
// поля давления на поверхности (forces.cpp).
// =====================================================
glm::vec3 lbmControlVolumeForce(float boxHalfX, float boxHalfY, float boxHalfZ) {
    if (!lbmInitialized) return glm::vec3(0.0f);
    const size_t need = (size_t)lbmNx * (size_t)lbmNy * (size_t)lbmNz;
    if (lbmRho.size() != need) return glm::vec3(0.0f);

    auto clampSide = [](int v, int n) { return v < 1 ? 1 : (v > n - 2 ? n - 2 : v); };
    const int cx = (int)(lbmNx * 0.5f);
    const int cy = (int)(lbmNy * 0.5f);
    const int cz = (int)(lbmNz * 0.5f);
    const int hx = std::max(2, (int)(lbmNx * boxHalfX));
    const int hy = std::max(2, (int)(lbmNy * boxHalfY));
    const int hz = std::max(2, (int)(lbmNz * boxHalfZ));
    const int x0 = clampSide(cx - hx, lbmNx), x1 = clampSide(cx + hx, lbmNx);
    const int y0 = clampSide(cy - hy, lbmNy), y1 = clampSide(cy + hy, lbmNy);
    const int z0 = clampSide(cz - hz, lbmNz), z1 = clampSide(cz + hz, lbmNz);

    double fx = 0.0, fy = 0.0, fz = 0.0;
    // n — ВНЕШНЯЯ нормаль грани, знак уже в ней: домножать на направление
    // грани ещё раз нельзя (иначе давление на входной грани складывается с
    // давлением на выходной вместо вычитания — так был получен Cd = -39).
    auto add = [&](int cell, float nx, float ny, float nz) {
        if (cell < 0 || (size_t)cell >= need) return;
        if (lbmIsSolid[cell]) return;
        const float rho = lbmRho[cell];
        const float ux = lbmUx[cell], uy = lbmUy[cell], uz = lbmUz[cell];
        const float p = (1.0f / 3.0f) * (rho - 1.0f);
        const float un = ux * nx + uy * ny + uz * nz;
        fx += p * nx + rho * ux * un;
        fy += p * ny + rho * uy * un;
        fz += p * nz + rho * uz * un;
    };
    // Внешняя нормаль контрольного объёма: на дальней грани +, на ближней −.
    for (int z = z0; z <= z1; ++z)
        for (int y = y0; y <= y1; ++y) {
            add((z * lbmNy + y) * lbmNx + x0, -1.0f, 0.0f, 0.0f);
            add((z * lbmNy + y) * lbmNx + x1, +1.0f, 0.0f, 0.0f);
        }
    for (int z = z0; z <= z1; ++z)
        for (int x = x0; x <= x1; ++x) {
            add((z * lbmNy + y0) * lbmNx + x, 0.0f, -1.0f, 0.0f);
            add((z * lbmNy + y1) * lbmNx + x, 0.0f, +1.0f, 0.0f);
        }
    for (int y = y0; y <= y1; ++y)
        for (int x = x0; x <= x1; ++x) {
            add((z0 * lbmNy + y) * lbmNx + x, 0.0f, 0.0f, -1.0f);
            add((z1 * lbmNy + y) * lbmNx + x, 0.0f, 0.0f, +1.0f);
        }
    // Сила на тело = минус поток импульса через контрольную поверхность.
    return glm::vec3((float)(-fx), (float)(-fy), (float)(-fz));
}

// Проекция твёрдого тела на плоскость, перпендикулярную оси axis (в ячейках):
// число уникальных пар индексов вдоль двух других осей, где есть твёрдая ячейка.
float lbmProjectedAreaCells(int axis) {
    if (!lbmInitialized) return 0.0f;
    const size_t need = (size_t)lbmNx * (size_t)lbmNy * (size_t)lbmNz;
    if (lbmIsSolid.size() != need) return 0.0f;
    const char* solid = lbmIsSolid.data();
    std::vector<char> hit(need, 0);
    double area = 0.0;
    for (int z = 0; z < lbmNz; ++z)
        for (int y = 0; y < lbmNy; ++y)
            for (int x = 0; x < lbmNx; ++x) {
                const int cell = (z * lbmNy + y) * lbmNx + x;
                if (!solid[cell]) continue;
                int a, b, aMax;
                if (axis == 0)      { a = y; b = z; aMax = lbmNy; }
                else if (axis == 1) { a = x; b = z; aMax = lbmNx; }
                else                { a = x; b = y; aMax = lbmNx; }
                const size_t k = (size_t)b * (size_t)aMax + (size_t)a;
                if (k < hit.size() && !hit[k]) { hit[k] = 1; area += 1.0; }
            }
    return (float)area;
}

void computeLBMForcesFromLBM() {
    lbmReynolds = computeLBMRe();
    aeroReNumber = lbmReynolds;
}

static bool computeControlVolumeForceWorldFrom(
    const std::vector<float>& rhoVec,
    const std::vector<float>& uxVec,
    const std::vector<float>& uyVec,
    const std::vector<float>& uzVec,
    int step, float avgRho, glm::vec3* outForceN)
{
    if (!outForceN || !lbmInitialized) return false;
    *outForceN = glm::vec3(0.0f);
    if (step < 80) return false;
    if (lbmParams.useGround || aeroGroundEffect) return false;
    if (lbmBlockageRatio > 0.22f) return false;
    if (!std::isfinite(avgRho) || std::fabs(avgRho - 1.0f) > 0.05f) return false;
    if (lbmNx < 8 || lbmNy < 8 || lbmNz < 8) return false;
    const size_t need = (size_t)lbmNx * (size_t)lbmNy * (size_t)lbmNz;
    if (rhoVec.size() != need || uxVec.size() != need || uyVec.size() != need || uzVec.size() != need ||
        lbmIsSolid.size() != need || lbmIsGround.size() != need)
        return false;

    int sx0 = lbmNx, sx1 = -1, sy0 = lbmNy, sy1 = -1, sz0 = lbmNz, sz1 = -1;
    const char* solid = lbmIsSolid.data();
    const char* ground = lbmIsGround.data();
    for (int z = 0; z < lbmNz; ++z) {
        for (int y = 0; y < lbmNy; ++y) {
            const int row = (z * lbmNy + y) * lbmNx;
            for (int x = 0; x < lbmNx; ++x) {
                if (!solid[row + x]) continue;
                if (x < sx0) sx0 = x;
                if (x > sx1) sx1 = x;
                if (y < sy0) sy0 = y;
                if (y > sy1) sy1 = y;
                if (z < sz0) sz0 = z;
                if (z > sz1) sz1 = z;
            }
        }
    }
    if (sx1 < sx0) return false;

    const int margin = 2;
    const int x0 = sx0 - margin, x1 = sx1 + margin;
    const int y0 = sy0 - margin, y1 = sy1 + margin;
    const int z0 = sz0 - margin, z1 = sz1 + margin;
    if (x0 < 1 || x1 > lbmNx - 2 || y0 < 1 || y1 > lbmNy - 2 || z0 < 1 || z1 > lbmNz - 2)
        return false;

    const float areaX = lbmCellSizeY * lbmCellSizeZ;
    const float areaY = lbmCellSizeX * lbmCellSizeZ;
    const float areaZ = lbmCellSizeX * lbmCellSizeY;

    double fx = 0.0, fy = 0.0, fz = 0.0;
    bool hitSolid = false;
    auto addFace = [&](int cell, float nx, float ny, float nz, float faceArea) {
        if (solid[cell] || ground[cell]) { hitSolid = true; return; }
        const float r = rhoVec[cell];
        const float ux = uxVec[cell], uy = uyVec[cell], uz = uzVec[cell];
        if (!std::isfinite(r) || !std::isfinite(ux) || !std::isfinite(uy) || !std::isfinite(uz)) return;
        const float p = (1.0f / 3.0f) * (r - 1.0f);
        const float un = ux * nx + uy * ny + uz * nz;
        fx += (double)(p * nx + r * ux * un) * (double)faceArea;
        fy += (double)(p * ny + r * uy * un) * (double)faceArea;
        fz += (double)(p * nz + r * uz * un) * (double)faceArea;
    };

    for (int z = z0; z <= z1 && !hitSolid; ++z)
        for (int y = y0; y <= y1 && !hitSolid; ++y) {
            addFace((z * lbmNy + y) * lbmNx + x0, -1.0f, 0.0f, 0.0f, areaX);
            addFace((z * lbmNy + y) * lbmNx + x1, +1.0f, 0.0f, 0.0f, areaX);
        }
    for (int z = z0; z <= z1 && !hitSolid; ++z)
        for (int x = x0; x <= x1 && !hitSolid; ++x) {
            addFace((z * lbmNy + y0) * lbmNx + x, 0.0f, -1.0f, 0.0f, areaY);
            addFace((z * lbmNy + y1) * lbmNx + x, 0.0f, +1.0f, 0.0f, areaY);
        }
    for (int y = y0; y <= y1 && !hitSolid; ++y)
        for (int x = x0; x <= x1 && !hitSolid; ++x) {
            addFace((z0 * lbmNy + y) * lbmNx + x, 0.0f, 0.0f, -1.0f, areaZ);
            addFace((z1 * lbmNy + y) * lbmNx + x, 0.0f, 0.0f, +1.0f, areaZ);
        }
    if (hitSolid) return false;

    float inUx, inUy, inUz;
    computeInletVelocityLB(inUx, inUy, inUz);
    float U0 = std::sqrt(inUx * inUx + inUy * inUy + inUz * inUz);
    if (!std::isfinite(U0) || U0 < 1e-6f) U0 = 0.08f;
    float velScale = sanitizeVelScale(flowSpeed, U0);

    const float rhoPhys = (std::isfinite(airDensity) && airDensity > 0.01f) ? airDensity : 1.225f;
    const float fScale = rhoPhys * velScale * velScale;
    glm::vec3 res((float)(-fx) * fScale, (float)(-fy) * fScale, (float)(-fz) * fScale);
    if (!std::isfinite(res.x) || !std::isfinite(res.y) || !std::isfinite(res.z)) return false;
    *outForceN = res;
    return true;
}

bool lbmControlVolumeForceWorld(glm::vec3* outForceN) {
    if (!outForceN || !lbmInitialized) return false;
    if (s_cachedCVValid) {
        *outForceN = s_cachedCVForceN;
        return true;
    }
    return computeControlVolumeForceWorldFrom(
        lbmRho, lbmUx, lbmUy, lbmUz, lbmCurrentStep, lbmAvgRho, outForceN);
}

glm::vec3 lbmMomentumExchangeForceLB() {
    if (!lbmInitialized || !s_memValid) return glm::vec3(0.0f);
    return s_memForceLB;
}

bool lbmMomentumExchangeForceWorld(glm::vec3* outForceN, glm::vec3* outMomentNm) {
    if (!outForceN || !lbmInitialized || !s_memValid) return false;
    *outForceN = glm::vec3(0.0f);
    if (outMomentNm) *outMomentNm = glm::vec3(0.0f);
    if (lbmCurrentStep < 1) return false;

    float inUx, inUy, inUz;
    computeInletVelocityLB(inUx, inUy, inUz);
    float U0 = std::sqrt(inUx * inUx + inUy * inUy + inUz * inUz);
    if (!std::isfinite(U0) || U0 < 1e-6f) U0 = 0.08f;
    const float velScale = sanitizeVelScale(flowSpeed, U0);
    const float rhoPhys = (std::isfinite(airDensity) && airDensity > 0.01f) ? airDensity : 1.225f;
    const float csAvg = std::max(1e-6f, std::cbrt(std::max(1e-12f, lbmCellSizeX * lbmCellSizeY * lbmCellSizeZ)));
    const float fScale = rhoPhys * velScale * velScale * csAvg * csAvg;

    const glm::vec3 resF = s_memForceLB * fScale;
    if (!std::isfinite(resF.x) || !std::isfinite(resF.y) || !std::isfinite(resF.z)) return false;
    *outForceN = resF;

    if (outMomentNm) {
        const float mScale = fScale * csAvg;
        const glm::vec3 resM = s_memMomentLB * mScale;
        if (!std::isfinite(resM.x) || !std::isfinite(resM.y) || !std::isfinite(resM.z)) return false;
        *outMomentNm = resM;
    }
    return true;
}

bool lbmIsMovingBodyActive() {
    return s_movingBodyActive;
}

void lbmClearMovingBody() {
    if (s_movingBodyActive && s_gpuLbmActive) {
        cudaLbmShutdown();
        s_gpuLbmActive = false;
    }
    s_movingBodyActive = false;
    s_movingBodyToWorld = glm::mat4(1.0f);
    s_movingWorldToBody = glm::mat4(1.0f);
    s_movingLinVelWorld = glm::vec3(0.0f);
    s_movingAngVelWorld = glm::vec3(0.0f);
    s_movingLinVelLB = glm::vec3(0.0f);
    s_movingAngVelLB = glm::vec3(0.0f);
}

void lbmSetMovingBody(const glm::mat4& bodyToWorld, const glm::vec3& comWorld,
                      const glm::vec3& linVelWorld, const glm::vec3& angVelWorld) {
    if (!lbmInitialized) return;
    const size_t totalSz = (size_t)lbmNx * (size_t)lbmNy * (size_t)lbmNz;
    if (totalSz == 0 || lbmIsSolid.size() != totalSz || s_lbmSDF.size() != totalSz) return;

    float inUx, inUy, inUz;
    computeInletVelocityLB(inUx, inUy, inUz);
    float U0 = std::sqrt(inUx * inUx + inUy * inUy + inUz * inUz);
    if (!std::isfinite(U0) || U0 < 1e-6f) U0 = 0.08f;
    const float velScale = sanitizeVelScale(flowSpeed, U0);
    const float csAvg = std::max(1e-6f, (lbmCellSizeX + lbmCellSizeY + lbmCellSizeZ) / 3.0f);
    const float dtLB = csAvg / velScale;

    s_movingComWorld = comWorld;
    s_movingComCell = glm::vec3(
        (comWorld.x - lbmMinX) / std::max(1e-6f, lbmCellSizeX),
        (comWorld.y - lbmMinY) / std::max(1e-6f, lbmCellSizeY),
        (comWorld.z - lbmMinZ) / std::max(1e-6f, lbmCellSizeZ));
    s_movingLinVelWorld = linVelWorld;
    s_movingAngVelWorld = angVelWorld;
    s_movingLinVelLB = linVelWorld / velScale;
    s_movingAngVelLB = angVelWorld * dtLB;

    float maxDiff = s_movingBodyActive ? 0.0f : 1e6f;
    if (s_movingBodyActive) {
        for (int cIdx = 0; cIdx < 4; ++cIdx) {
            for (int rIdx = 0; rIdx < 4; ++rIdx) {
                const float d = std::fabs(bodyToWorld[cIdx][rIdx] - s_movingBodyToWorld[cIdx][rIdx]);
                const float normD = (cIdx == 3 && rIdx < 3) ? (d / csAvg) : d;
                if (normD > maxDiff) maxDiff = normD;
            }
        }
    }
    s_movingBodyActive = true;
    if (maxDiff < 0.02f) return;

    if (s_asyncThread.joinable()) lbmStopAsyncWorker();

    s_movingBodyToWorld = bodyToWorld;
    s_movingWorldToBody = glm::inverse(bodyToWorld);

    const bool hasSDF = !g_distanceField.empty() && g_voxNx > 0 && g_voxNy > 0 && g_voxNz > 0;
    // When GPU LBM is active and SDF is on device, lbmMovingBodyKernel handles re-voxelization & refill in VRAM
    if (s_gpuLbmActive && hasSDF) return;

    s_prevSolidTmp = lbmIsSolid;
    const bool hasVox = !g_voxelData.empty() && g_voxNx > 0 && g_voxNy > 0 && g_voxNz > 0;
    const float bx = hasVox ? (g_voxMaxX - g_voxMinX) / (float)g_voxNx : 1.0f;
    const float by = hasVox ? (g_voxMaxY - g_voxMinY) / (float)g_voxNy : 1.0f;
    const float bz = hasVox ? (g_voxMaxZ - g_voxMinZ) / (float)g_voxNz : 1.0f;
    const int* vox = hasVox ? g_voxelData.data() : nullptr;
    const char* groundPtr = lbmIsGround.data();
    char* solidPtr = lbmIsSolid.data();
    float* sdfPtr = s_lbmSDF.data();
    const glm::mat4 invM = s_movingWorldToBody;

    #ifdef _OPENMP
    #pragma omp parallel for
    #endif
    for (int z = 0; z < lbmNz; ++z) {
        const float pz = lbmMinZ + (z + 0.5f) * lbmCellSizeZ;
        for (int y = 0; y < lbmNy; ++y) {
            const float py = lbmMinY + (y + 0.5f) * lbmCellSizeY;
            const int row = (z * lbmNy + y) * lbmNx;
            for (int x = 0; x < lbmNx; ++x) {
                const int cell = row + x;
                if (groundPtr[cell]) { solidPtr[cell] = 0; sdfPtr[cell] = 0.5f * csAvg; continue; }
                const float px = lbmMinX + (x + 0.5f) * lbmCellSizeX;
                const glm::vec3 pLoc = glm::vec3(invM * glm::vec4(px, py, pz, 1.0f));
                float d = 1e6f;
                bool isSol = false;
                if (hasSDF) {
                    if (pLoc.x >= g_voxMinX && pLoc.x <= g_voxMaxX &&
                        pLoc.y >= g_voxMinY && pLoc.y <= g_voxMaxY &&
                        pLoc.z >= g_voxMinZ && pLoc.z <= g_voxMaxZ) {
                        const float fx = (pLoc.x - g_voxMinX) / std::max(1e-9f, bx) - 0.5f;
                        const float fy = (pLoc.y - g_voxMinY) / std::max(1e-9f, by) - 0.5f;
                        const float fz = (pLoc.z - g_voxMinZ) / std::max(1e-9f, bz) - 0.5f;
                        const int ix0 = (int)std::floor(fx), iy0 = (int)std::floor(fy), iz0 = (int)std::floor(fz);
                        const int ix1 = ix0 + 1, iy1 = iy0 + 1, iz1 = iz0 + 1;
                        if (ix0 >= 0 && iy0 >= 0 && iz0 >= 0 && ix1 < g_voxNx && iy1 < g_voxNy && iz1 < g_voxNz) {
                            const float tx = fx - ix0, ty = fy - iy0, tz = fz - iz0;
                            const float* df = g_distanceField.data();
                            const size_t nxy = (size_t)g_voxNx * (size_t)g_voxNy;
                            const size_t base = (size_t)iz0 * nxy + (size_t)iy0 * (size_t)g_voxNx + (size_t)ix0;
                            const float c00 = df[base] * (1.0f - tx) + df[base + 1] * tx;
                            const float c10 = df[base + g_voxNx] * (1.0f - tx) + df[base + g_voxNx + 1] * tx;
                            const float c01 = df[base + nxy] * (1.0f - tx) + df[base + nxy + 1] * tx;
                            const float c11 = df[base + nxy + g_voxNx] * (1.0f - tx) + df[base + nxy + g_voxNx + 1] * tx;
                            d = (c00 * (1.0f - ty) + c10 * ty) * (1.0f - tz) + (c01 * (1.0f - ty) + c11 * ty) * tz;
                        } else {
                            const int gx = glm::clamp((int)std::floor((pLoc.x - g_voxMinX) / std::max(1e-9f, bx)), 0, g_voxNx - 1);
                            const int gy = glm::clamp((int)std::floor((pLoc.y - g_voxMinY) / std::max(1e-9f, by)), 0, g_voxNy - 1);
                            const int gz = glm::clamp((int)std::floor((pLoc.z - g_voxMinZ) / std::max(1e-9f, bz)), 0, g_voxNz - 1);
                            d = g_distanceField[(size_t)(gz * g_voxNy + gy) * g_voxNx + gx];
                        }
                        if (!std::isfinite(d)) d = 1e6f;
                        isSol = (d <= 0.0f);
                    }
                } else if (hasVox) {
                    const int gx = (int)std::floor((pLoc.x - g_voxMinX) / std::max(1e-9f, bx));
                    const int gy = (int)std::floor((pLoc.y - g_voxMinY) / std::max(1e-9f, by));
                    const int gz = (int)std::floor((pLoc.z - g_voxMinZ) / std::max(1e-9f, bz));
                    if (gx >= 0 && gx < g_voxNx && gy >= 0 && gy < g_voxNy && gz >= 0 && gz < g_voxNz) {
                        isSol = (vox[(gz * g_voxNy + gy) * g_voxNx + gx] == 1);
                        d = isSol ? (-0.5f * csAvg) : (0.5f * csAvg);
                    }
                }
                solidPtr[cell] = isSol ? 1 : 0;
                sdfPtr[cell] = d;
            }
        }
    }

    // Refill newly uncovered fluid cells and zero newly covered solid cells
    const int total = (int)totalSz;
    float* fPtr = f.data();
    const char* prevPtr = s_prevSolidTmp.data();
    const int off6[6][3] = {{1,0,0},{-1,0,0},{0,1,0},{0,-1,0},{0,0,1},{0,0,-1}};
    #ifdef _OPENMP
    #pragma omp parallel for
    #endif
    for (int cell = 0; cell < total; ++cell) {
        if (!prevPtr[cell] && solidPtr[cell]) {
            lbmRho[cell] = 1.0f;
            lbmUx[cell] = 0.0f; lbmUy[cell] = 0.0f; lbmUz[cell] = 0.0f;
            for (int qi = 0; qi < Q; ++qi)
                fPtr[(size_t)qi * totalSz + (size_t)cell] = w[qi];
        } else if (prevPtr[cell] && !solidPtr[cell] && !groundPtr[cell]) {
            const int x = cell % lbmNx;
            const int y = (cell / lbmNx) % lbmNy;
            const int z = cell / (lbmNx * lbmNy);
            float sumR = 0.0f, sumUx = 0.0f, sumUy = 0.0f, sumUz = 0.0f;
            int cnt = 0;
            for (int k = 0; k < 6; ++k) {
                const int nx = x + off6[k][0], ny = y + off6[k][1], nz = z + off6[k][2];
                if (nx < 0 || nx >= lbmNx || ny < 0 || ny >= lbmNy || nz < 0 || nz >= lbmNz) continue;
                const int nb = (nz * lbmNy + ny) * lbmNx + nx;
                if (!prevPtr[nb] && !solidPtr[nb] && !groundPtr[nb]) {
                    sumR += lbmRho[nb];
                    sumUx += lbmUx[nb];
                    sumUy += lbmUy[nb];
                    sumUz += lbmUz[nb];
                    cnt++;
                }
            }
            float rho = 1.0f, ux = 0.0f, uy = 0.0f, uz = 0.0f;
            if (cnt > 0) {
                const float invC = 1.0f / (float)cnt;
                rho = glm::clamp(sumR * invC, 0.7f, 1.3f);
                ux = sumUx * invC; uy = sumUy * invC; uz = sumUz * invC;
            } else {
                const glm::vec3 r((float)x + 0.5f - s_movingComCell.x,
                                  (float)y + 0.5f - s_movingComCell.y,
                                  (float)z + 0.5f - s_movingComCell.z);
                const glm::vec3 uw = s_movingLinVelLB + glm::cross(s_movingAngVelLB, r);
                ux = uw.x; uy = uw.y; uz = uw.z;
            }
            float usqr = ux*ux + uy*uy + uz*uz;
            if (usqr > 0.09f) {
                const float sc = std::sqrt(0.09f / usqr);
                ux *= sc; uy *= sc; uz *= sc;
                usqr = ux*ux + uy*uy + uz*uz;
            }
            lbmRho[cell] = rho;
            lbmUx[cell] = ux; lbmUy[cell] = uy; lbmUz[cell] = uz;
            for (int qi = 0; qi < Q; ++qi)
                fPtr[(size_t)qi * totalSz + (size_t)cell] = computeEquilibriumFast(qi, rho, ux, uy, uz, usqr);
        }
    }

    // Recompute wall distance & fluid count & tile masks
    std::fill(lbmWallDist.begin(), lbmWallDist.end(), (unsigned char)255);
    for (int cell = 0; cell < total; ++cell)
        if (solidPtr[cell] || groundPtr[cell]) lbmWallDist[cell] = 0;
    for (int z = 0; z < lbmNz; ++z)
        for (int y = 0; y < lbmNy; ++y) {
            const int row = (z * lbmNy + y) * lbmNx;
            for (int x = 0; x < lbmNx; ++x) {
                unsigned char d = lbmWallDist[row + x];
                if (d == 0) continue;
                if (x > 0 && lbmWallDist[row + x - 1] + 1 < d) d = lbmWallDist[row + x - 1] + 1;
                if (y > 0 && lbmWallDist[row - lbmNx + x] + 1 < d) d = lbmWallDist[row - lbmNx + x] + 1;
                if (z > 0 && lbmWallDist[row - lbmNx * lbmNy + x] + 1 < d) d = lbmWallDist[row - lbmNx * lbmNy + x] + 1;
                lbmWallDist[row + x] = d;
            }
        }
    for (int z = lbmNz - 1; z >= 0; --z)
        for (int y = lbmNy - 1; y >= 0; --y) {
            const int row = (z * lbmNy + y) * lbmNx;
            for (int x = lbmNx - 1; x >= 0; --x) {
                unsigned char d = lbmWallDist[row + x];
                if (d == 0) continue;
                if (x < lbmNx - 1 && lbmWallDist[row + x + 1] + 1 < d) d = lbmWallDist[row + x + 1] + 1;
                if (y < lbmNy - 1 && lbmWallDist[row + lbmNx + x] + 1 < d) d = lbmWallDist[row + lbmNx + x] + 1;
                if (z < lbmNz - 1 && lbmWallDist[row + lbmNx * lbmNy + x] + 1 < d) d = lbmWallDist[row + lbmNx * lbmNy + x] + 1;
                lbmWallDist[row + x] = d;
            }
        }
    sFluidCells = 0;
    for (int cell = 0; cell < total; ++cell)
        if (!solidPtr[cell] && !groundPtr[cell]) ++sFluidCells;
    if (sFluidCells < 1) sFluidCells = 1;
    rebuildLBMTiles();
}

bool lbmValidateInitialization() {
    if (!lbmInitialized) return false;
    if (lbmNx <= 0 || lbmNy <= 0 || lbmNz <= 0) return false;
    int total = lbmNx*lbmNy*lbmNz;
    if ((int)lbmRho.size() != total) return false;
    if ((int)f.size() != total*Q) return false;
    for (float rho : lbmRho) if (!std::isfinite(rho) || rho < 0.5f || rho > 1.5f) return false;
    return true;
}
bool lbmValidateConservation() {
    if (!lbmInitialized) return true;
    double avg = 0;
    int count = 0;
    for (float r : lbmRho) if (std::isfinite(r)) { avg += r; count++; }
    if (count == 0) return false;
    avg /= count;
    return std::fabs(avg - 1.0f) <= 0.1f; // строже — 10%
}
bool lbmValidateBoundaryConditions() {
    if (!lbmInitialized) return true;
    float inUx, inUy, inUz;
    computeInletVelocityLB(inUx, inUy, inUz);
    float mag = std::sqrt(inUx*inUx + inUy*inUy + inUz*inUz);
    return std::isfinite(mag) && mag >= 1e-6f && mag <= 0.2f;
}
bool lbmValidateSolidHandling() {
    if (!lbmInitialized) return true;
    for (size_t i = 0; i < lbmIsSolid.size(); ++i) {
        if (lbmIsSolid[i]) {
            if (std::fabs(lbmUx[i]) > 1e-4f || std::fabs(lbmUy[i]) > 1e-4f || std::fabs(lbmUz[i]) > 1e-4f) return false;
        }
    }
    return true;
}
bool lbmValidateRealisticAero() {
    if (!lbmInitialized) return true;
    float maxP = -1e9f, minP = 1e9f;
    for (float p : lbmPressure) {
        if (!std::isfinite(p)) return false;
        if (p > maxP) maxP = p;
        if (p < minP) minP = p;
    }
    float q = 0.5f * airDensity * flowSpeed*flowSpeed;
    if (fabsf(maxP) > q*1.5f || fabsf(minP) > q*1.5f) return false;
    for (float tke : lbmTKEField) if (tke < -1e-3f || !std::isfinite(tke) || tke > 10.0f) return false;
    for (float v : lbmVorticityMag) if (v < -1e-3f || !std::isfinite(v) || v > 1e4f) return false;
    return true;
}
bool lbmValidateStability() {
    if (!lbmInitialized) return true;
    if (!std::isfinite(lbmAvgRho) || lbmAvgRho < 0.8f || lbmAvgRho > 1.2f) return false;
    if (!std::isfinite(lbmMaxVelocityLB) || lbmMaxVelocityLB > 0.35f) return false;
    if (!std::isfinite(lbmAvgKineticEnergy) || lbmAvgKineticEnergy > 0.1f) return false;
    return true;
}

float getLBMMachWorld(const glm::vec3& worldPos) {
    glm::vec3 v = getLBMVelocityWorld(worldPos);
    float mag = glm::length(v);
    if (!std::isfinite(mag)) return 0.0f;
    float a = speedOfSound;
    if (a < 1.0f) a = 340.0f;
    return mag / a;
}

float getLBMHelicityWorld(const glm::vec3& worldPos) {
    if (!lbmInitialized) return 0.0f;
    float fx = (worldPos.x - lbmMinX) / lbmCellSizeX;
    float fy = (worldPos.y - lbmMinY) / lbmCellSizeY;
    float fz = (worldPos.z - lbmMinZ) / lbmCellSizeZ;
    int ix = (int)std::floor(fx), iy = (int)std::floor(fy), iz = (int)std::floor(fz);
    if (ix <= 0 || ix >= lbmNx-1 || iy <= 0 || iy >= lbmNy-1 || iz <= 0 || iz >= lbmNz-1) return 0.0f;
    int cell = (iz*lbmNy + iy)*lbmNx + ix;
    if (cell < 0 || cell >= (int)lbmVorticityMag.size()) return 0.0f;
    glm::vec3 vel = getLBMVelocityWorld(worldPos);
    int xm = cell-1, xp = cell+1;
    int ym = cell-lbmNx, yp = cell+lbmNx;
    int zm = cell-lbmNx*lbmNy, zp = cell+lbmNx*lbmNy;
    int total = lbmNx*lbmNy*lbmNz;
    if (xm<0||xp>=total||ym<0||yp>=total||zm<0||zp>=total) return 0.0f;
    float duz_dy = (lbmUzWorld[yp] - lbmUzWorld[ym]) * 0.5f;
    float duy_dz = (lbmUyWorld[zp] - lbmUyWorld[zm]) * 0.5f;
    float dux_dz = (lbmUxWorld[zp] - lbmUxWorld[zm]) * 0.5f;
    float duz_dx = (lbmUzWorld[xp] - lbmUzWorld[xm]) * 0.5f;
    float duy_dx = (lbmUyWorld[xp] - lbmUyWorld[xm]) * 0.5f;
    float dux_dy = (lbmUxWorld[yp] - lbmUxWorld[ym]) * 0.5f;
    glm::vec3 omega(duz_dy - duy_dz, dux_dz - duz_dx, duy_dx - dux_dy);
    float helicity = glm::dot(vel, omega);
    if (!std::isfinite(helicity)) return 0.0f;
    float vMag = glm::length(vel);
    float oMag = glm::length(omega);
    if (vMag < 1e-6f || oMag < 1e-6f) return 0.0f;
    return helicity / (vMag * oMag);
}

float getLBMTotalPressureWorld(const glm::vec3& worldPos) {
    glm::vec3 v = getLBMVelocityWorld(worldPos);
    float mag2 = glm::dot(v,v);
    if (!std::isfinite(mag2)) return airPressure;
    float rho = airDensity;
    float pStatic = airPressure;
    // v1.11.0 fix: скобки для тернарного оператора
    // v1.26.0: то же трилинейное давление, что и у карты, иначе полное давление
    // «прыгало» на границах ячеек
    float lbmP = 0.0f;
    getLBMPressureWorldChecked(worldPos, &lbmP);
    pStatic += lbmP;
    float pt = pStatic + 0.5f * rho * mag2;
    return std::isfinite(pt) ? pt : airPressure;
}

void drawLBMUI() {}
