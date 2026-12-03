#ifndef AEROS_LBM_INTERNAL_H
#define AEROS_LBM_INTERNAL_H
// =====================================================
// Aeros Engine — внутренние структуры, константы и межмодульные объявления LBM D3Q19.
// Подключается только из единиц трансляции aeros/src/lbm/*.cpp.
// =====================================================

#include "../lbm.h"
#include "../thermal_lbm.h"
#include "../version.h"
#include "../globals.h"
#include "../debug_log.h"
#include "../flow_field.h"
#include "../voxel_grid.h"
#include "../forces.h"
#include "../atmosphere.h"
#include "../mem_budget.h"
#include "../cuda_api.h"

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

// Константы решётки D3Q19 и инлайновые горячие ядра равновесия
inline constexpr int Q = 19;
inline constexpr int c[19][3] = {
    {0,0,0},
    {1,0,0}, {-1,0,0}, {0,1,0}, {0,-1,0}, {0,0,1}, {0,0,-1},
    {1,1,0}, {-1,-1,0}, {1,-1,0}, {-1,1,0},
    {1,0,1}, {-1,0,-1}, {1,0,-1}, {-1,0,1},
    {0,1,1}, {0,-1,-1}, {0,1,-1}, {0,-1,1}
};
inline constexpr float w[19] = {
    1.0f/3.0f,
    1.0f/18.0f, 1.0f/18.0f, 1.0f/18.0f, 1.0f/18.0f, 1.0f/18.0f, 1.0f/18.0f,
    1.0f/36.0f, 1.0f/36.0f, 1.0f/36.0f, 1.0f/36.0f,
    1.0f/36.0f, 1.0f/36.0f, 1.0f/36.0f, 1.0f/36.0f,
    1.0f/36.0f, 1.0f/36.0f, 1.0f/36.0f, 1.0f/36.0f
};
inline constexpr int opp[19] = {
    0, 2,1,4,3,6,5, 8,7,10,9, 12,11,14,13, 16,15,18,17
};
inline constexpr float kVanDriest[7] = {
    0.0f,
    0.3934693403f,
    0.6321205588f,
    0.7768698399f,
    0.8646647168f,
    0.9179150014f,
    0.9502129316f
};
inline constexpr float cs2 = 1.0f/3.0f;
inline constexpr float invCs2 = 3.0f;
inline constexpr float invCs2SqHalf = 4.5f;

inline int idx3D(int x, int y, int z) { return (z*lbmNy + y)*lbmNx + x; }
inline size_t fIdx(int cell, int q, int total) { return (size_t)q * (size_t)total + (size_t)cell; }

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


static inline float sanitizeVelScale(float speed, float u0) {
    if (!std::isfinite(u0) || u0 < 1e-6f) u0 = 0.08f;
    if (!std::isfinite(speed) || speed < 0.0f) return 20.0f;
    float s = speed / u0;
    if (!std::isfinite(s) || s > 1.0e6f) return 20.0f;
    if (s < 0.01f) s = 0.01f;
    return s;
}


// Межмодульное состояние LBM (определено в lbm_solver.cpp / lbm_worker.cpp)
namespace aeros_lbm_detail {
extern float s_autoStopPrevCd;
extern bool  s_autoStopHasPrev;
extern int   s_autoStopStableTicks;
extern bool  s_gpuLbmActive;

extern float sBodyMin[3], sBodyMax[3];
extern int   sBodyN[3];
extern bool  sHasBody;

extern float sInitFlowSpeed, sInitAz, sInitEl;
extern int   sInitFlowAxis, sInitFlowSign;
extern bool  sInitGroundEn;
extern float sInitGroundH;
extern bool  sInitUseGround;
extern float sInitGroundHeight;
extern float sInitAirDensity;

extern LBMFieldState s_workerState;
extern LBMFieldState s_readySnap;
extern LBMFieldState s_recycleSnap;
extern std::mutex s_snapMtx;
extern std::mutex s_asyncMtx;
extern std::condition_variable s_asyncCV;
extern std::thread s_asyncThread;
extern std::atomic<bool> s_asyncStop;
extern std::atomic<bool> s_asyncRunning;
extern int s_asyncPendingSteps;

extern bool s_cachedCVValid;
extern glm::vec3 s_cachedCVForceN;
extern bool s_memValid;
extern glm::vec3 s_memForceLB;
extern glm::vec3 s_memMomentLB;

extern bool s_movingBodyActive;
extern glm::mat4 s_movingBodyToWorld;
extern glm::mat4 s_movingWorldToBody;
extern glm::vec3 s_movingComWorld;
extern glm::vec3 s_movingComCell;
extern glm::vec3 s_movingLinVelWorld;
extern glm::vec3 s_movingAngVelWorld;
extern glm::vec3 s_movingLinVelLB;
extern glm::vec3 s_movingAngVelLB;
extern std::vector<char> s_prevSolidTmp;

extern int   sFluidCells;
extern std::vector<unsigned char> lbmWallDist;
extern std::vector<float> s_lbmSDF;
extern float s_maxNuTRatio;
extern float s_lastEnstrophy;
extern float s_lastResidualU;

extern std::vector<float> f;

void computeInletVelocityLB(float& ux, float& uy, float& uz);
void computeFlowAxis(int& axis, int& sign, glm::vec3& dirNorm);
void rebuildLBMTiles();
void stepLBMCPUImpl(int steps, bool updateWorldFields, LBMFieldState* st);
void computeLBMVorticityAndQImpl(LBMFieldState* st);
bool computeControlVolumeForceWorldFrom(
    const std::vector<float>& rhoVec,
    const std::vector<float>& uxVec,
    const std::vector<float>& uyVec,
    const std::vector<float>& uzVec,
    int step, float avgRho, glm::vec3* outForceN);
} // namespace aeros_lbm_detail

#endif // AEROS_LBM_INTERNAL_H
