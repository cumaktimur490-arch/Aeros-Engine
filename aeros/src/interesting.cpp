#include "version.h"   // v1.36.0 — версия в журнале из одного места
#include "interesting.h"
#include "globals.h"
#include "flow_field.h"
#include "lbm.h"
#include "forces.h"
#include "voxel_grid.h"
#include "atmosphere.h"
#include "cuda_api.h"
#include "debug_log.h"

#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/quaternion.hpp>
#include <cmath>
#include <algorithm>
#include <iostream>
#include <random>
#include <chrono>

#ifdef _OPENMP
#include <omp.h>
#endif

// Globals
std::vector<SmokeParticle> g_smokeParticles;
std::vector<float> g_smokeDensityField;
int g_smokeNx = 32, g_smokeNy = 24, g_smokeNz = 32;
float g_smokeMinX = -2, g_smokeMinY = -1, g_smokeMinZ = -2;
float g_smokeMaxX = 2, g_smokeMaxY = 1, g_smokeMaxZ = 2;

std::vector<VortexCore> g_vortexCores;
FlightState g_flightState;
LICData g_licData;
std::vector<AcousticSource> g_acousticSources;
std::vector<std::vector<StreakPoint>> g_streaklines;
float g_perfInterestingMs = 0.0f;

static std::mt19937 rng(42);

// =====================================================
// Schlieren — градиент плотности |∇ρ|
// В сжимаемом течении ρ ~ p/(R T), p = p_inf + q*Cp
// ∇ρ ~ ∇p / (R T) — через градиент Cp и скорости
// Реальный шлирен: яркость ∝ ∂ρ/∂y (вертикальный нож)
// =====================================================
SchlierenData computeSchlierenAt(const glm::vec3& pos) {
    SchlierenData data{};
    float eps = maxDim * 0.015f;
    if (eps < 0.001f) eps = 0.01f;

    // Центральная точка
    glm::vec3 v0 = computeVelocityFieldCPU(pos, flowParams);
    float vMag0 = glm::length(v0);
    float p0 = 101325.0f; // упрощенно, реальное через Cp
    // Cp = 1 - (V/Vinf)², p = p_inf + q*Cp
    float Vinf = flowSpeed;
    if (Vinf < 0.1f) Vinf = 2.0f;
    float Cp0 = 1.0f - (vMag0*vMag0)/(Vinf*Vinf);
    float qInf = 0.5f * airDensity * Vinf*Vinf;
    p0 = airPressure + qInf * Cp0;
    float rho0 = p0 / (287.05f * airTemperature);

    // Градиенты по 6 соседям
    glm::vec3 posX = pos + glm::vec3(eps,0,0), posY = pos + glm::vec3(0,eps,0), posZ = pos + glm::vec3(0,0,eps);
    glm::vec3 posXm = pos - glm::vec3(eps,0,0), posYm = pos - glm::vec3(0,eps,0), posZm = pos - glm::vec3(0,0,eps);

    auto getRho = [&](glm::vec3 pp)->float {
        glm::vec3 vv = computeVelocityFieldCPU(pp, flowParams);
        float vm = glm::length(vv);
        float cp = 1.0f - (vm*vm)/(Vinf*Vinf);
        cp = std::max(-3.0f, std::min(cp, 1.0f));
        float pp_ = airPressure + qInf * cp;
        float rr = pp_ / (287.05f * airTemperature);
        if (!std::isfinite(rr)) rr = airDensity;
        return rr;
    };

    float rhoXp = getRho(posX), rhoXm = getRho(posXm);
    float rhoYp = getRho(posY), rhoYm = getRho(posYm);
    float rhoZp = getRho(posZ), rhoZm = getRho(posZm);

    float dRhoDx = (rhoXp - rhoXm) / (2.0f*eps);
    float dRhoDy = (rhoYp - rhoYm) / (2.0f*eps);
    float dRhoDz = (rhoZp - rhoZm) / (2.0f*eps);

    data.gradRho = glm::vec3(dRhoDx, dRhoDy, dRhoDz);
    data.gradRhoMag = glm::length(data.gradRho);
    data.density = rho0;

    // Лапласиан для shadowgraph ∇²ρ
    float lapl = (rhoXp + rhoXm + rhoYp + rhoYm + rhoZp + rhoZm - 6.0f*rho0) / (eps*eps);
    data.laplRho = lapl;

    if (!std::isfinite(data.gradRhoMag)) data.gradRhoMag = 0;
    if (!std::isfinite(data.laplRho)) data.laplRho = 0;
    return data;
}

float computeDensityGradientMagnitude(const glm::vec3& pos) {
    return computeSchlierenAt(pos).gradRhoMag;
}

glm::vec3 getSchlierenColor(float gradMag, float sensitivity, bool useColor) {
    // Нормализуем: типичный |∇ρ| ~ 0.1-10 kg/m⁴
    float t = gradMag * sensitivity * 5.0f;
    t = glm::clamp(t, 0.0f, 1.0f);
    // Шлирен — обычно черно-белый с ножом, но цветной красивее
    if (!useColor) {
        // Grayscale: 0.5 + k*grad, нож вертикальный — зависит от dρ/dy
        float gray = 0.5f + (t-0.5f)*0.8f;
        return glm::vec3(gray);
    } else {
        // Цветной шлирен: радужный по величине градиента
        if (t < 0.25f) {
            float k = t/0.25f;
            return glm::vec3(0.0f, k*0.5f, 0.5f+0.5f*k);
        } else if (t < 0.5f) {
            float k = (t-0.25f)/0.25f;
            return glm::vec3(0.0f, 0.5f+0.5f*k, 1.0f-k*0.3f);
        } else if (t < 0.75f) {
            float k = (t-0.5f)/0.25f;
            return glm::vec3(k*0.8f, 1.0f, 0.7f-0.7f*k);
        } else {
            float k = (t-0.75f)/0.25f;
            return glm::vec3(0.8f+0.2f*k, 1.0f-0.5f*k, 0.0f);
        }
    }
}

// =====================================================
// Oblique Shock — θ-β-M relation
// tanθ = 2 cotβ (M1² sin²β -1) / (M1²(γ+cos2β)+2)
// Решаем численно для β по M и θ
// =====================================================
float prandtlMeyerFunction(float mach) {
    if (mach < 1.0f) return 0.0f;
    const float gamma = 1.4f;
    float term1 = sqrtf((gamma+1.0f)/(gamma-1.0f));
    float term2 = sqrtf((gamma-1.0f)/(gamma+1.0f)*(mach*mach-1.0f));
    float term3 = sqrtf(mach*mach-1.0f);
    float nu = term1 * atanf(term2) - atanf(term3);
    return nu; // радианы
}

float solveObliqueShockAngle(float mach, float deflectionDeg) {
    if (mach < 1.01f) return 0.0f;
    if (fabsf(deflectionDeg) < 0.01f) return asinf(1.0f/mach) * 57.29578f; // Mach angle

    const float gamma = 1.4f;
    float theta = glm::radians(deflectionDeg);
    float M1 = mach;

    // Диапазон β: от μ = arcsin(1/M) до 90°
    float mu = asinf(1.0f/M1);
    float betaLow = mu + 0.001f;
    float betaHigh = glm::radians(89.0f);

    // Функция f(β) = tanθ - 2cotβ(M²sin²β-1)/(M²(γ+cos2β)+2)
    auto f = [&](float beta)->float {
        float sinB = sinf(beta), cosB = cosf(beta);
        float sin2B = sinB*sinB;
        float M1n2 = M1*M1*sin2B;
        if (M1n2 <= 1.0f) return -1.0f; // нет решения, дозвуковой нормальный
        float tanTheta = 2.0f * (cosB/sinB) * (M1n2 - 1.0f) / (M1*M1*(gamma + cosf(2.0f*beta)) + 2.0f);
        return tanTheta - tanf(theta);
    };

    // Бисекция для слабого скачка (обычно используется)
    float fLow = f(betaLow);
    // Ищем первый корень от mu вверх
    float bestBeta = mu;
    bool found = false;
    // Сканируем для поиска смены знака
    int steps = 100;
    float prevBeta = betaLow;
    float prevF = fLow;
    for (int i=1; i<=steps; ++i) {
        float b = betaLow + (betaHigh-betaLow)*i/steps;
        float fv = f(b);
        if (prevF * fv < 0) {
            // Бисекция между prevBeta и b
            float lo = prevBeta, hi = b;
            for (int iter=0; iter<30; ++iter) {
                float mid = (lo+hi)*0.5f;
                float fm = f(mid);
                if (fabsf(fm) < 1e-5f) { bestBeta = mid; found = true; break; }
                float flo = f(lo);
                if (flo * fm < 0) hi = mid;
                else lo = mid;
            }
            if (!found) bestBeta = (lo+hi)*0.5f;
            found = true;
            break; // слабый скачок
        }
        prevBeta = b;
        prevF = fv;
    }

    if (!found) return mu * 57.29578f; // если не нашли, возвращаем угол Маха
    return bestBeta * 57.29578f;
}

ShockWaveData computeObliqueShock(float machUpstream, float deflectionDeg, const glm::vec3& pos, const glm::vec3& flowDir) {
    ShockWaveData data{};
    data.hasShock = false;
    if (machUpstream < 1.05f) return data;

    const float gamma = 1.4f;
    float betaDeg = solveObliqueShockAngle(machUpstream, deflectionDeg);
    float beta = glm::radians(betaDeg);
    float theta = glm::radians(deflectionDeg);

    float sinBeta = sinf(beta);
    float M1n = machUpstream * sinBeta;
    if (M1n < 1.0f) return data;

    // Нормальный скачок соотношения
    float M1n2 = M1n*M1n;
    float pRatio = 1.0f + 2.0f*gamma/(gamma+1.0f)*(M1n2-1.0f);
    float rhoRatio = ((gamma+1.0f)*M1n2) / ((gamma-1.0f)*M1n2 + 2.0f);
    float tRatio = pRatio / rhoRatio;
    float M2n2 = (M1n2 + 2.0f/(gamma-1.0f)) / (2.0f*gamma/(gamma-1.0f)*M1n2 - 1.0f);
    float M2n = sqrtf(M2n2);
    float M2 = M2n / sinf(beta - theta);

    data.hasShock = true;
    data.shockAngle = betaDeg;
    data.deflectionAngle = deflectionDeg;
    data.pressureRatio = pRatio;
    data.densityRatio = rhoRatio;
    data.tempRatio = tRatio;
    data.machNormal1 = M1n;
    data.machNormal2 = M2n;
    data.mach2 = M2;
    data.shockOrigin = pos;
    // Нормаль к скачку: повернута от flowDir на β
    glm::vec3 up(0,1,0);
    if (fabsf(glm::dot(flowDir, up)) > 0.9f) up = glm::vec3(0,0,1);
    glm::vec3 perp = glm::normalize(glm::cross(flowDir, up));
    data.shockNormal = glm::normalize(flowDir * sinf(beta) + perp * cosf(beta));

    return data;
}

float computeMachAngle(float mach) {
    if (mach <= 1.0f) return 90.0f;
    return asinf(1.0f/mach) * 57.29578f;
}

glm::vec3 getShockColor(float pressureRatio) {
    float t = glm::clamp((pressureRatio-1.0f)/4.0f, 0.0f, 1.0f);
    if (t < 0.5f) {
        float k = t*2.0f;
        return glm::vec3(0.2f+k*0.8f, 0.4f+k*0.3f, 1.0f-k*0.5f);
    } else {
        float k = (t-0.5f)*2.0f;
        return glm::vec3(1.0f, 0.7f-k*0.5f, 0.5f-k*0.5f);
    }
}

ExpansionFanData computePrandtlMeyerFan(float mach1, float deflectionDeg) {
    ExpansionFanData data{};
    data.hasFan = false;
    if (mach1 < 1.01f) return data;
    if (deflectionDeg <= 0) return data; // расширение только при повороте от потока

    float nu1 = prandtlMeyerFunction(mach1);
    float nu2 = nu1 + glm::radians(deflectionDeg);
    // Максимальный ν_max = π/2*(√((γ+1)/(γ-1))-1) ≈ 130.45° для γ=1.4
    const float nuMax = 2.27685f; // 130.45° в рад
    if (nu2 > nuMax) nu2 = nuMax;

    // Обратная функция ν->M численно
    float mach2 = mach1;
    // Бисекция по M
    float lo = mach1, hi = 10.0f;
    for (int i=0; i<40; ++i) {
        float mid = (lo+hi)*0.5f;
        float nuMid = prandtlMeyerFunction(mid);
        if (nuMid < nu2) lo = mid;
        else hi = mid;
        mach2 = mid;
    }

    // Изоэнтропические соотношения
    const float gamma = 1.4f;
    float term1 = 1.0f + (gamma-1.0f)/2.0f*mach1*mach1;
    float term2 = 1.0f + (gamma-1.0f)/2.0f*mach2*mach2;
    float pRatio = powf(term1/term2, gamma/(gamma-1.0f));

    data.hasFan = true;
    data.nu1 = nu1 * 57.29578f;
    data.nu2 = nu2 * 57.29578f;
    data.expansionAngle = deflectionDeg;
    data.pressureRatio = pRatio;
    data.mach2 = mach2;
    return data;
}

// =====================================================
// Volumetric Smoke Tunnel — лагранжевы частицы с GPU (CUDA) / CPU RK4 адвекцией
// =====================================================
static std::vector<float> s_smokePosXYZ;
static int s_smokeSpawnSeq = 0;

void initSmokeTunnel() {
    g_smokeParticles.clear();
    g_smokeDensityField.clear();
    s_smokePosXYZ.clear();
    s_smokeSpawnSeq = 0;
}

void updateSmokeTunnel(float dt) {
    if (!aeroVolumetricEnabled) {
        if (!g_smokeParticles.empty()) g_smokeParticles.clear();
        return;
    }
    if (!std::isfinite(dt) || dt <= 0.0f) return;
    const float dtStep = glm::clamp(dt, 1e-4f, 0.05f);

    const float Lref = (std::isfinite(maxDim) && maxDim > 1e-4f) ? maxDim : 1.0f;
    const glm::vec3 domMin = lbmInitialized
        ? glm::vec3(lbmMinX, lbmMinY, lbmMinZ)
        : (center - glm::vec3(2.5f * Lref));
    const glm::vec3 domMax = lbmInitialized
        ? glm::vec3(lbmMaxX, lbmMaxY, lbmMaxZ)
        : (center + glm::vec3(2.5f * Lref));

    const float az = glm::radians(std::isfinite(flowAzimuth) ? flowAzimuth : 0.0f);
    const float el = glm::radians(std::isfinite(flowElevation) ? flowElevation : 0.0f);
    glm::vec3 fdir(std::cos(el) * std::cos(az), std::sin(el), std::cos(el) * std::sin(az));
    const float fdLen = glm::length(fdir);
    fdir = (fdLen > 1e-6f) ? (fdir / fdLen) : glm::vec3(1.0f, 0.0f, 0.0f);

    glm::vec3 upRef = (std::fabs(fdir.y) < 0.9f) ? glm::vec3(0.0f, 1.0f, 0.0f) : glm::vec3(0.0f, 0.0f, 1.0f);
    glm::vec3 right = glm::normalize(glm::cross(upRef, fdir));
    glm::vec3 up    = glm::normalize(glm::cross(fdir, right));

    const int nInj = glm::clamp(aeroSmokeInjectors, 1, 32);
    const int maxParticles = std::min(2400, std::max(64, nInj * 128));
    if ((int)g_smokeParticles.capacity() < maxParticles) {
        g_smokeParticles.reserve((size_t)maxParticles);
        s_smokePosXYZ.reserve((size_t)maxParticles * 3);
    }

    const glm::vec3 domSize = glm::max(domMax - domMin, glm::vec3(1e-3f));
    // Compute exact distance from center to domain boundary along -fdir
    float maxBack = 1e9f;
    for (int ax = 0; ax < 3; ++ax) {
        if (fdir[ax] > 1e-4f)       maxBack = std::min(maxBack, (center[ax] - domMin[ax]) / fdir[ax]);
        else if (fdir[ax] < -1e-4f) maxBack = std::min(maxBack, (center[ax] - domMax[ax]) / fdir[ax]);
    }
    const float spawnDist = std::min(1.25f * Lref, 0.80f * std::max(0.05f * Lref, maxBack));
    const glm::vec3 rakeCenter = center - fdir * spawnDist;
    const float spanUp = std::fabs(up.x) * domSize.x + std::fabs(up.y) * domSize.y + std::fabs(up.z) * domSize.z;
    const float rakeHalf = std::min(0.65f * Lref, 0.35f * spanUp);
    const float speedMag = (std::isfinite(flowSpeed) && flowSpeed > 0.01f) ? flowSpeed : 10.0f;
    const float lifeEst = std::max(0.5f, (4.0f * Lref) / speedMag);
    const float dens0 = glm::clamp(std::isfinite(aeroSmokeDensity) ? aeroSmokeDensity : 1.0f, 0.1f, 2.5f);

    const int perTickBudget = std::min(nInj * 2, maxParticles - (int)g_smokeParticles.size());
    for (int k = 0; k < perTickBudget; ++k) {
        const int idx = s_smokeSpawnSeq++;
        const int row = idx % nInj;
        const float tRow = (nInj > 1) ? ((float)row / (float)(nInj - 1) - 0.5f) : 0.0f;
        const float jitter = std::min(0.03f * Lref, 0.10f * domSize.z) * std::sin((float)idx * 1.618034f);
        glm::vec3 p0 = rakeCenter + up * (tRow * 2.0f * rakeHalf) + right * jitter;
        p0 = glm::clamp(p0, domMin + 0.02f * domSize, domMax - 0.02f * domSize);
        SmokeParticle sp{};
        sp.pos = p0;
        sp.vel = fdir * speedMag;
        sp.density = dens0;
        sp.temperature = airTemperature;
        sp.age = 0.0f;
        sp.lifetime = lifeEst;
        g_smokeParticles.push_back(sp);
    }

    const int n = (int)g_smokeParticles.size();
    if (n == 0) return;

    bool gpuMoved = false;
    CudaLbmVelocityGrid grid{};
    if (useCUDA && lbmIsGpuActive() && lbmGetCudaVelocityGrid(grid)) {
        s_smokePosXYZ.resize((size_t)n * 3);
        for (int i = 0; i < n; ++i) {
            s_smokePosXYZ[(size_t)i * 3 + 0] = g_smokeParticles[i].pos.x;
            s_smokePosXYZ[(size_t)i * 3 + 1] = g_smokeParticles[i].pos.y;
            s_smokePosXYZ[(size_t)i * 3 + 2] = g_smokeParticles[i].pos.z;
        }
        if (cudaUpdateParticlesLBM(s_smokePosXYZ.data(), n, dtStep, 4, &grid, 1, 1)) {
            for (int i = 0; i < n; ++i) {
                const glm::vec3 oldP = g_smokeParticles[i].pos;
                const glm::vec3 newP(s_smokePosXYZ[(size_t)i * 3 + 0],
                                     s_smokePosXYZ[(size_t)i * 3 + 1],
                                     s_smokePosXYZ[(size_t)i * 3 + 2]);
                g_smokeParticles[i].pos = newP;
                g_smokeParticles[i].vel = (newP - oldP) / dtStep;
            }
            gpuMoved = true;
        } else {
            char cErr[512] = {0};
            if (cudaConsumeError(cErr, sizeof(cErr))) {
                DBG_PHYS("Smoke CUDA advection fallback -> CPU: %s", cErr);
            }
        }
    }

    if (!gpuMoved) {
        const float halfDt = 0.5f * dtStep;
        const float inv6Dt = dtStep / 6.0f;
        #ifdef _OPENMP
        #pragma omp parallel for schedule(static) if(n >= 128)
        #endif
        for (int i = 0; i < n; ++i) {
            const glm::vec3 p = g_smokeParticles[i].pos;
            const glm::vec3 k1 = computeVelocityFieldCPU(p, flowParams);
            const glm::vec3 k2 = computeVelocityFieldCPU(p + halfDt * k1, flowParams);
            const glm::vec3 k3 = computeVelocityFieldCPU(p + halfDt * k2, flowParams);
            const glm::vec3 k4 = computeVelocityFieldCPU(p + dtStep * k3, flowParams);
            const glm::vec3 vMean = (k1 + 2.0f * k2 + 2.0f * k3 + k4) * (1.0f / 6.0f);
            g_smokeParticles[i].pos = p + inv6Dt * (k1 + 2.0f * k2 + 2.0f * k3 + k4);
            g_smokeParticles[i].vel = vMean;
        }
    }

    const float diss = glm::clamp(std::isfinite(aeroSmokeDissipation) ? aeroSmokeDissipation : 0.2f, 0.0f, 5.0f);
    const float decay = std::exp(-diss * dtStep);
    const bool hasSDF = !g_distanceField.empty() && g_voxNx > 0;
    size_t writeIdx = 0;
    for (int i = 0; i < n; ++i) {
        SmokeParticle& sp = g_smokeParticles[i];
        sp.age += dtStep;
        sp.density *= decay;
        if (!std::isfinite(sp.pos.x) || !std::isfinite(sp.pos.y) || !std::isfinite(sp.pos.z)) continue;
        if (sp.age >= sp.lifetime || sp.density < 0.02f) continue;
        if (sp.pos.x < domMin.x || sp.pos.x > domMax.x ||
            sp.pos.y < domMin.y || sp.pos.y > domMax.y ||
            sp.pos.z < domMin.z || sp.pos.z > domMax.z) continue;
        if (hasSDF && sampleSDFCPU(sp.pos) <= 0.0f) continue;
        if (writeIdx != (size_t)i) g_smokeParticles[writeIdx] = sp;
        ++writeIdx;
    }
    g_smokeParticles.resize(writeIdx);
}

void shutdownSmokeTunnel() {
    g_smokeParticles.clear();
    g_smokeDensityField.clear();
    s_smokePosXYZ.clear();
    s_smokeSpawnSeq = 0;
}

glm::vec3 sampleSmokeDensity(const glm::vec3& pos) {
    if (g_smokeDensityField.empty()) return glm::vec3(0);
    float csx = (g_smokeMaxX - g_smokeMinX)/g_smokeNx;
    float csy = (g_smokeMaxY - g_smokeMinY)/g_smokeNy;
    float csz = (g_smokeMaxZ - g_smokeMinZ)/g_smokeNz;
    float fx = (pos.x - g_smokeMinX)/csx - 0.5f;
    float fy = (pos.y - g_smokeMinY)/csy - 0.5f;
    float fz = (pos.z - g_smokeMinZ)/csz - 0.5f;
    int ix = (int)std::floor(fx), iy = (int)std::floor(fy), iz = (int)std::floor(fz);
    if (ix<0||ix>=g_smokeNx-1||iy<0||iy>=g_smokeNy-1||iz<0||iz>=g_smokeNz-1) return glm::vec3(0);
    float tx = fx-ix, ty = fy-iy, tz = fz-iz;
    int idx000 = (iz*g_smokeNy+iy)*g_smokeNx+ix;
    int idx100 = idx000+1, idx010 = idx000+g_smokeNx, idx110 = idx010+1;
    int idx001 = idx000+g_smokeNx*g_smokeNy, idx101 = idx001+1, idx011 = idx001+g_smokeNx, idx111 = idx011+1;
    float c00 = g_smokeDensityField[idx000]*(1-tx)+g_smokeDensityField[idx100]*tx;
    float c01 = g_smokeDensityField[idx001]*(1-tx)+g_smokeDensityField[idx101]*tx;
    float c10 = g_smokeDensityField[idx010]*(1-tx)+g_smokeDensityField[idx110]*tx;
    float c11 = g_smokeDensityField[idx011]*(1-tx)+g_smokeDensityField[idx111]*tx;
    float c0 = c00*(1-ty)+c10*ty;
    float c1 = c01*(1-ty)+c11*ty;
    float dens = c0*(1-tz)+c1*tz;
    return glm::vec3(dens);
}

float computeVolumetricTransmittance(const glm::vec3& start, const glm::vec3& end, int steps) {
    glm::vec3 dir = end - start;
    float len = glm::length(dir);
    if (len < 1e-6f) return 1.0f;
    dir /= len;
    float stepLen = len/steps;
    float tau = 0.0f;
    for (int i=0; i<steps; ++i) {
        glm::vec3 p = start + dir * (i+0.5f)*stepLen;
        float d = sampleSmokeDensity(p).x;
        tau += d * stepLen * aeroSmokeOpacity * 2.0f;
    }
    return expf(-tau);
}

// =====================================================
// Vortex Tubes — извлечение вихревых ядер по Q-критерию и λ2
// =====================================================
void extractVortexCores() {
    auto t0 = std::chrono::high_resolution_clock::now();
    g_vortexCores.clear();

    // Сетка для поиска — вокруг модели
    int res = 24;
    float minX = center.x - maxDim*0.8f, maxX = center.x + maxDim*2.5f;
    float minY = center.y - maxDim*0.8f, maxY = center.y + maxDim*0.8f;
    float minZ = center.z - maxDim*0.8f, maxZ = center.z + maxDim*0.8f;

    std::vector<glm::vec3> candidates;
    const float Lref = std::max(1e-4f, maxDim);
    const float omega0 = std::max(1e-3f, flowSpeed / Lref);
    const float qThresh = 0.25f * omega0 * omega0;
    const float vort2Thresh = 0.64f * omega0 * omega0;

    #ifdef _OPENMP
    #pragma omp parallel
    {
        std::vector<glm::vec3> local;
        #pragma omp for nowait
        for (int k=0; k<res; ++k)
            for (int j=0; j<res; ++j)
                for (int i=0; i<res; ++i) {
                    float x = minX + (maxX-minX)*i/(res-1);
                    float y = minY + (maxY-minY)*j/(res-1);
                    float z = minZ + (maxZ-minZ)*k/(res-1);
                    glm::vec3 pos(x,y,z);
                    if (sampleSDFCPU(pos) < 0.05f * Lref) continue; // внутри
                    // Вычисляем Q и вихрь
                    float eps = Lref * 0.02f;
                    glm::vec3 vx = computeVelocityFieldCPU(pos + glm::vec3(eps,0,0) , flowParams) - computeVelocityFieldCPU(pos - glm::vec3(eps,0,0), flowParams);
                    glm::vec3 vy = computeVelocityFieldCPU(pos + glm::vec3(0,eps,0) , flowParams) - computeVelocityFieldCPU(pos - glm::vec3(0,eps,0), flowParams);
                    glm::vec3 vz = computeVelocityFieldCPU(pos + glm::vec3(0,0,eps) , flowParams) - computeVelocityFieldCPU(pos - glm::vec3(0,0,eps), flowParams);
                    vx /= (2*eps); vy /= (2*eps); vz /= (2*eps);
                    // Градиент скорости
                    float dudx = vx.x, dudy = vy.x, dudz = vz.x;
                    float dvdx = vx.y, dvdy = vy.y, dvdz = vz.y;
                    float dwdx = vx.z, dwdy = vy.z, dwdz = vz.z;

                    float S2 = dudx*dudx + dvdy*dvdy + dwdz*dwdz + 0.5f*((dudy+dvdx)*(dudy+dvdx)+(dudz+dwdx)*(dudz+dwdx)+(dvdz+dwdy)*(dvdz+dwdy));
                    float vortx = dwdy - dvdz, vorty = dudz - dwdx, vortz = dvdx - dudy;
                    float vort2 = vortx*vortx + vorty*vorty + vortz*vortz;
                    float Q = 0.5f*(0.5f*vort2 - S2);

                    if (Q > qThresh && vort2 > vort2Thresh) {
                        local.push_back(pos);
                    }
                }
        #pragma omp critical
        candidates.insert(candidates.end(), local.begin(), local.end());
    }
    #else
    for (int k=0; k<res; ++k)
        for (int j=0; j<res; ++j)
            for (int i=0; i<res; ++i) {
                float x = minX + (maxX-minX)*i/(res-1);
                float y = minY + (maxY-minY)*j/(res-1);
                float z = minZ + (maxZ-minZ)*k/(res-1);
                glm::vec3 pos(x,y,z);
                if (sampleSDFCPU(pos) < 0.05f * Lref) continue;
                float eps = Lref * 0.02f;
                glm::vec3 vx = computeVelocityFieldCPU(pos + glm::vec3(eps,0,0) , flowParams) - computeVelocityFieldCPU(pos - glm::vec3(eps,0,0), flowParams);
                glm::vec3 vy = computeVelocityFieldCPU(pos + glm::vec3(0,eps,0) , flowParams) - computeVelocityFieldCPU(pos - glm::vec3(0,eps,0), flowParams);
                glm::vec3 vz = computeVelocityFieldCPU(pos + glm::vec3(0,0,eps) , flowParams) - computeVelocityFieldCPU(pos - glm::vec3(0,0,eps), flowParams);
                vx /= (2*eps); vy /= (2*eps); vz /= (2*eps);
                float dudx = vx.x, dudy = vy.x, dudz = vz.x;
                float dvdx = vx.y, dvdy = vy.y, dvdz = vz.y;
                float dwdx = vx.z, dwdy = vy.z, dwdz = vz.z;
                float S2 = dudx*dudx + dvdy*dvdy + dwdz*dwdz + 0.5f*((dudy+dvdx)*(dudy+dvdx)+(dudz+dwdx)*(dudz+dwdx)+(dvdz+dwdy)*(dvdz+dwdy));
                float vortx = dwdy - dvdz, vorty = dudz - dwdx, vortz = dvdx - dudy;
                float vort2 = vortx*vortx + vorty*vorty + vortz*vortz;
                float Q = 0.5f*(0.5f*vort2 - S2);
                if (Q > qThresh && vort2 > vort2Thresh) candidates.push_back(pos);
            }
    #endif

    // Кластеризация кандидатов в ядра
    int maxCores = aeroVortexTubeCount;
    if ((int)candidates.size() > maxCores*10) {
        // Выбираем случайные
        std::shuffle(candidates.begin(), candidates.end(), rng);
        candidates.resize(maxCores*10);
    }

    // Простая кластеризация по расстоянию
    std::vector<bool> used(candidates.size(), false);
    for (size_t i=0; i<candidates.size() && (int)g_vortexCores.size()<maxCores; ++i) {
        if (used[i]) continue;
        glm::vec3 cluster = candidates[i];
        int count = 1;
        for (size_t j=i+1; j<candidates.size(); ++j) {
            if (used[j]) continue;
            if (glm::length(candidates[j]-cluster) < maxDim*0.15f) {
                cluster = (cluster*float(count) + candidates[j])/(float)(count+1);
                count++; used[j]=true;
            }
        }
        used[i]=true;

        // Вычисляем свойства ядра
        glm::vec3 v = computeVelocityFieldCPU(cluster, flowParams);
        float eps = maxDim*0.02f;
        glm::vec3 vx = computeVelocityFieldCPU(cluster + glm::vec3(eps,0,0) , flowParams) - computeVelocityFieldCPU(cluster - glm::vec3(eps,0,0), flowParams);
        glm::vec3 vy = computeVelocityFieldCPU(cluster + glm::vec3(0,eps,0) , flowParams) - computeVelocityFieldCPU(cluster - glm::vec3(0,eps,0), flowParams);
        glm::vec3 vz = computeVelocityFieldCPU(cluster + glm::vec3(0,0,eps) , flowParams) - computeVelocityFieldCPU(cluster - glm::vec3(0,0,eps), flowParams);
        vx /= (2*eps); vy /= (2*eps); vz /= (2*eps);
        float dwdy = vy.z, dvdz = vz.y, dudz = vz.x, dwdx = vx.z, dvdx = vx.y, dudy = vy.x;
        glm::vec3 vort(dwdy - dvdz, dudz - dwdx, dvdx - dudy);
        float vortMag = glm::length(vort);
        float helicity = glm::dot(v, vort);
        float dudx = vx.x, dvdy = vy.y, dwdz = vz.z;
        float S2 = dudx*dudx + dvdy*dvdy + dwdz*dwdz + 0.5f*((dudy+dvdx)*(dudy+dvdx)+(dudz+dwdx)*(dudz+dwdx)+(dvdz+dwdy)*(dvdz+dwdy));
        float Q = 0.5f*(0.5f*vortMag*vortMag - S2);

        VortexCore core;
        core.position = cluster;
        core.direction = vortMag>1e-6f ? vort/vortMag : glm::vec3(1,0,0);
        core.strength = vortMag;
        core.helicity = helicity;
        core.qCrit = Q;
        core.radius = aeroVortexTubeRadius * (1.0f + vortMag*0.02f);
        core.linePoints = traceVortexLine(cluster, 80, Lref*0.02f);
        if (core.linePoints.size() > 5) g_vortexCores.push_back(core);
    }

    auto t1 = std::chrono::high_resolution_clock::now();
    perfVortexMs = std::chrono::duration<float, std::milli>(t1-t0).count();
}

std::vector<glm::vec3> traceVortexLine(const glm::vec3& seed, int maxSteps, float stepSize) {
    std::vector<glm::vec3> line;
    line.reserve(maxSteps);
    const float Lref = std::max(1e-4f, maxDim);
    const float eps = Lref * 0.02f;
    auto sampleVortDir = [&](const glm::vec3& p, glm::vec3& outDir) -> bool {
        if (!std::isfinite(p.x) || sampleSDFCPU(p) < 0.02f * Lref) return false;
        glm::vec3 vx = computeVelocityFieldCPU(p + glm::vec3(eps,0,0), flowParams) - computeVelocityFieldCPU(p - glm::vec3(eps,0,0), flowParams);
        glm::vec3 vy = computeVelocityFieldCPU(p + glm::vec3(0,eps,0), flowParams) - computeVelocityFieldCPU(p - glm::vec3(0,eps,0), flowParams);
        glm::vec3 vz = computeVelocityFieldCPU(p + glm::vec3(0,0,eps), flowParams) - computeVelocityFieldCPU(p - glm::vec3(0,0,eps), flowParams);
        vx /= (2.0f * eps); vy /= (2.0f * eps); vz /= (2.0f * eps);
        glm::vec3 vort(vy.z - vz.y, vz.x - vx.z, vx.y - vy.x);
        float vm = glm::length(vort);
        if (!std::isfinite(vm) || vm < 1e-6f) return false;
        outDir = vort / vm;
        return true;
    };

    glm::vec3 pos = seed;
    glm::vec3 prevDir(0.0f);
    bool hasPrevDir = false;
    line.push_back(pos);
    for (int i=0; i<maxSteps; ++i) {
        glm::vec3 d1;
        if (!sampleVortDir(pos, d1)) break;
        if (hasPrevDir && glm::dot(d1, prevDir) < 0.25f) break;

        glm::vec3 mid = pos + d1 * (0.5f * stepSize);
        glm::vec3 d2;
        if (!sampleVortDir(mid, d2)) d2 = d1;
        if (glm::dot(d2, d1) < 0.25f) break;

        pos += d2 * stepSize;
        if (!std::isfinite(pos.x) || glm::length(pos - center) > Lref * 4.0f) break;
        if (sampleSDFCPU(pos) < 0.02f * Lref) break;
        prevDir = d2;
        hasPrevDir = true;
        line.push_back(pos);
    }
    return line;
}

void updateVortexTubes(float dt) {
    // Обновляем радиус по helicity
    for (auto& core : g_vortexCores) {
        core.radius = aeroVortexTubeRadius * (1.0f + fabsf(core.helicity)*0.01f);
    }
}

glm::vec3 getVortexTubeColor(float helicity, float strength) {
    // Helicity coloring: правый вихрь — красный, левый — синий, сила — яркость
    float t = glm::clamp(helicity * 0.05f * aeroVortexHelicityScale, -1.0f, 1.0f);
    float s = glm::clamp(strength * 0.05f, 0.0f, 1.0f);
    if (t > 0) {
        return glm::vec3(0.8f+0.2f*s, 0.2f+0.3f*s*t, 0.2f);
    } else {
        return glm::vec3(0.2f, 0.3f+0.2f*s, 0.8f+0.2f*s);
    }
}

// =====================================================
// Flight Dynamics 6DOF (AI_PHYSICS_CONTRACT §3.1)
// RK4 integration of position, velocity, unit quaternion orientation, and body angular velocity.
// =====================================================
void initFlightDynamics() {
    g_flightState.position = center + glm::vec3(0, maxDim*1.5f, 0);
    g_flightState.velocity = glm::vec3(flowSpeed, 0, 0);
    g_flightState.acceleration = glm::vec3(0);
    g_flightState.orientation = glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
    g_flightState.angles = glm::vec3(0);
    g_flightState.angVel = glm::vec3(0);
    g_flightState.angAccel = glm::vec3(0);
    g_flightState.mass = aeroFlightMass;
    if (g_flightState.mass < 0.1f) g_flightState.mass = 1.0f;
    const float Ibase = std::max(0.01f, aeroFlightInertia);
    g_flightState.inertia = glm::mat3(
        Ibase * 0.7f, 0.0f, 0.0f,
        0.0f, Ibase * 1.2f, 0.0f,
        0.0f, 0.0f, Ibase * 1.0f
    );
    g_flightState.thrust = aeroFlightThrust;
    float groundY = g_voxMinY + aeroGroundHeight;
    if (!std::isfinite(groundY)) groundY = minBB.y - maxDim * 0.1f;
    g_flightState.altitude = g_flightState.position.y - groundY;
    g_flightState.onGround = false;
    aeroFlightPos = g_flightState.position;
    aeroFlightVel = g_flightState.velocity;
    aeroFlightAngVel = g_flightState.angVel;
    aeroFlightAngles = g_flightState.angles;
    aeroFlightVelocity = glm::length(g_flightState.velocity);
    aeroFlightAltitude = g_flightState.altitude;
    std::cout << "[Interesting] Flight dynamics init mass=" << g_flightState.mass
              << " pos=" << g_flightState.position.x << "," << g_flightState.position.y << "," << g_flightState.position.z << std::endl;
}

void updateFlightDynamics(float dt, const glm::vec3& lift, const glm::vec3& drag, const glm::vec3& moment, const glm::vec3& cop) {
    if (!aeroFlightMode || dt <= 0.0f || !std::isfinite(dt)) return;
    if (dt > 0.1f) dt = 0.1f;

    g_flightState.mass = std::max(0.1f, aeroFlightMass);
    g_flightState.thrust = std::max(0.0f, aeroFlightThrust);

    const float mass = g_flightState.mass;
    glm::mat3 Ibody = g_flightState.inertia;
    if (!std::isfinite(Ibody[0][0]) || std::abs(glm::determinant(Ibody)) < 1e-9f) {
        const float Ibase = std::max(0.01f, aeroFlightInertia);
        Ibody = glm::mat3(
            Ibase * 0.7f, 0.0f, 0.0f,
            0.0f, Ibase * 1.2f, 0.0f,
            0.0f, 0.0f, Ibase * 1.0f
        );
        g_flightState.inertia = Ibody;
    }
    const glm::mat3 invIbody = glm::inverse(Ibody);

    float groundY = g_voxMinY + aeroGroundHeight;
    if (!std::isfinite(groundY)) groundY = minBB.y - maxDim * 0.1f;
    const float gearOffset = std::max(0.0f, maxDim) * 0.2f;
    const float contactY = groundY + gearOffset;

    // Spring-damper ground contact parameters scaled with mass
    const float ks = 250.0f * mass;
    const float cd = 2.0f * 0.75f * std::sqrt(ks * mass);

    const glm::vec3 safeLift = (std::isfinite(lift.x) && std::isfinite(lift.y) && std::isfinite(lift.z)) ? lift : glm::vec3(0.0f);
    const glm::vec3 safeDrag = (std::isfinite(drag.x) && std::isfinite(drag.y) && std::isfinite(drag.z)) ? drag : glm::vec3(0.0f);
    const glm::vec3 safeMoment = (std::isfinite(moment.x) && std::isfinite(moment.y) && std::isfinite(moment.z)) ? moment : glm::vec3(0.0f);
    const glm::vec3 safeCop = (std::isfinite(cop.x) && std::isfinite(cop.y) && std::isfinite(cop.z)) ? cop : center;
    const glm::vec3 gravity(0.0f, -9.81f * mass, 0.0f);

    const float windSpeed = std::sqrt(flowParams.vx*flowParams.vx + flowParams.vy*flowParams.vy + flowParams.vz*flowParams.vz);

    struct Deriv {
        glm::vec3 dPos;
        glm::vec3 dVel;
        glm::quat dQuat;
        glm::vec3 dOmega;
        glm::vec3 accel;
        glm::vec3 angAccel;
        bool onGround;
    };

    auto evalDeriv = [&](const glm::vec3& pos, const glm::vec3& vel, const glm::quat& qIn, const glm::vec3& omega) -> Deriv {
        Deriv d{};
        const glm::quat q = glm::normalize(qIn);

        // Thrust along body +X axis transformed to world frame
        const glm::vec3 thrustWorld = q * glm::vec3(g_flightState.thrust, 0.0f, 0.0f);
        glm::vec3 totalForce = safeLift + safeDrag + thrustWorld + gravity;

        // Ground reaction: spring-damper normal force + Coulomb friction (AI_PHYSICS_CONTRACT §3.1)
        const float pen = pos.y - contactY; // <= 0 means penetrating ground
        d.onGround = (pen <= 0.0f);
        if (d.onGround) {
            const float fn = std::max(0.0f, -ks * pen - cd * vel.y);
            totalForce.y += fn;
            const glm::vec3 vTan(vel.x, 0.0f, vel.z);
            const float vTanMag = glm::length(vTan);
            if (vTanMag > 1e-6f && fn > 0.0f) {
                const float muF = (g_flightState.thrust > 1e-3f) ? 0.02f : 0.40f;
                const glm::vec3 fFric = -muF * fn * (vTan / (vTanMag + 1e-4f));
                totalForce += fFric;
            }
        }

        // Aerodynamic moment around CoM with smooth V -> 0 singularity protection
        const float vAir = std::max(glm::length(vel), windSpeed);
        const float momentFade = glm::clamp(vAir / 1e-3f, 0.0f, 1.0f);
        const glm::vec3 rCop = lbmIsMovingBodyActive() ? glm::vec3(0.0f) : (safeCop - center);
        glm::vec3 totalMomentWorld = (safeMoment + glm::cross(rCop, safeLift + safeDrag)) * momentFade;

        // Convert world moment to body frame; optionally add physical auto-trim damping
        glm::vec3 momentBody = glm::conjugate(q) * totalMomentWorld;
        if (aeroFlightAutoTrim) {
            const glm::vec3 euler = glm::eulerAngles(q);
            momentBody -= omega * (2.0f * Ibody[0][0]);
            momentBody.x -= euler.x * (5.0f * Ibody[0][0]);
            momentBody.z -= euler.z * (5.0f * Ibody[2][2]);
        }

        // Rigid body Euler equation: I * dOmega/dt = M_body - omega x (I * omega)
        const glm::vec3 Iomega = Ibody * omega;
        const glm::vec3 angAcc = invIbody * (momentBody - glm::cross(omega, Iomega));

        // Quaternion kinematics: dq/dt = 0.5 * q * (0, omega)
        const glm::quat omegaQuat(0.0f, omega.x, omega.y, omega.z);
        const glm::quat dq = 0.5f * (q * omegaQuat);

        d.dPos = vel;
        d.dVel = totalForce / mass;
        d.dQuat = dq;
        d.dOmega = angAcc;
        d.accel = d.dVel;
        d.angAccel = angAcc;
        return d;
    };

    // Substep RK4 for unconditional stability on stiff ground contact
    const int substeps = std::max(1, (int)std::ceil(dt / (1.0f / 240.0f)));
    const float h = dt / (float)substeps;
    glm::vec3 pos = g_flightState.position;
    glm::vec3 vel = g_flightState.velocity;
    glm::quat q = glm::normalize(g_flightState.orientation);
    if (!std::isfinite(q.w) || !std::isfinite(q.x) || !std::isfinite(q.y) || !std::isfinite(q.z))
        q = glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
    glm::vec3 omega = g_flightState.angVel;

    Deriv lastD{};
    for (int s = 0; s < substeps; ++s) {
        const Deriv k1 = evalDeriv(pos, vel, q, omega);
        const Deriv k2 = evalDeriv(pos + 0.5f * h * k1.dPos,
                                   vel + 0.5f * h * k1.dVel,
                                   q + 0.5f * h * k1.dQuat,
                                   omega + 0.5f * h * k1.dOmega);
        const Deriv k3 = evalDeriv(pos + 0.5f * h * k2.dPos,
                                   vel + 0.5f * h * k2.dVel,
                                   q + 0.5f * h * k2.dQuat,
                                   omega + 0.5f * h * k2.dOmega);
        const Deriv k4 = evalDeriv(pos + h * k3.dPos,
                                   vel + h * k3.dVel,
                                   q + h * k3.dQuat,
                                   omega + h * k3.dOmega);

        pos   += (h / 6.0f) * (k1.dPos   + 2.0f * k2.dPos   + 2.0f * k3.dPos   + k4.dPos);
        vel   += (h / 6.0f) * (k1.dVel   + 2.0f * k2.dVel   + 2.0f * k3.dVel   + k4.dVel);
        q      = glm::normalize(q + (h / 6.0f) * (k1.dQuat + 2.0f * k2.dQuat + 2.0f * k3.dQuat + k4.dQuat));
        omega += (h / 6.0f) * (k1.dOmega + 2.0f * k2.dOmega + 2.0f * k3.dOmega + k4.dOmega);
        lastD = k1;
    }

    g_flightState.position = pos;
    g_flightState.velocity = vel;
    g_flightState.orientation = q;
    g_flightState.angVel = omega;
    g_flightState.acceleration = lastD.accel;
    g_flightState.angAccel = lastD.angAccel;
    g_flightState.onGround = (pos.y <= contactY);
    g_flightState.angles = glm::eulerAngles(q);
    g_flightState.altitude = pos.y - groundY;

    // Обновляем глобальные для UI
    aeroFlightPos = g_flightState.position;
    aeroFlightVel = g_flightState.velocity;
    aeroFlightAngVel = g_flightState.angVel;
    aeroFlightAngles = g_flightState.angles;
    aeroFlightVelocity = glm::length(g_flightState.velocity);
    aeroFlightAltitude = g_flightState.altitude;
}

void resetFlightDynamics() {
    initFlightDynamics();
}

glm::mat4 getFlightModelMatrix() {
    if (!aeroFlightMode) return glm::mat4(1.0f);
    glm::mat4 trans = glm::translate(glm::mat4(1.0f), g_flightState.position);
    glm::mat4 rot = glm::mat4_cast(glm::normalize(g_flightState.orientation));
    glm::mat4 toCom = glm::translate(glm::mat4(1.0f), -center);
    return trans * rot * toCom;
}

bool isFlightFlying() {
    return aeroFlightMode && !g_flightState.onGround && g_flightState.altitude > maxDim*0.2f;
}

// =====================================================
// LIC — Line Integral Convolution для поверхности
// =====================================================
void initLIC(int w, int h) {
    g_licData.width = w;
    g_licData.height = h;
    g_licData.noiseTex.resize(w*h);
    g_licData.licResult.resize(w*h);
    std::uniform_real_distribution<float> dist(0,1);
    for (int i=0; i<w*h; ++i) g_licData.noiseTex[i] = dist(rng);
    std::cout << "[Interesting] LIC init " << w << "x" << h << std::endl;
}

void computeLICOnSurface() {
    if (g_licData.noiseTex.empty()) return;
    int w = g_licData.width, h = g_licData.height;
    int steps = aeroLICSteps;
    float strength = aeroLICStrength;

    #ifdef _OPENMP
    #pragma omp parallel for
    #endif
    for (int y=0; y<h; ++y) {
        for (int x=0; x<w; ++x) {
            // Позиция на поверхности — упрощенно, используем UV как мировые координаты
            float u = float(x)/w, v = float(y)/h;
            glm::vec3 pos = center + glm::vec3((u-0.5f)*maxDim*2.0f, (v-0.5f)*maxDim, 0);
            // Skin friction direction — касательная компонента скорости у поверхности
            glm::vec3 vel = computeVelocityFieldCPU(pos, flowParams);
            glm::vec3 normal = glm::vec3(0,0,1); // упрощенно
            glm::vec3 tang = vel - normal * glm::dot(vel, normal);
            float len = glm::length(tang);
            if (len < 1e-6f) {
                g_licData.licResult[y*w+x] = g_licData.noiseTex[y*w+x];
                continue;
            }
            tang /= len;

            float acc = 0.0f;
            float weightSum = 0.0f;
            glm::vec3 pFwd = pos, pBwd = pos;
            for (int s=0; s<steps; ++s) {
                float wgt = expf(-float(s*s)/(steps*steps*0.5f));
                // Вперед
                pFwd += tang * maxDim*0.02f;
                glm::vec3 vf = computeVelocityFieldCPU(pFwd, flowParams);
                glm::vec3 tf = vf - normal * glm::dot(vf, normal);
                float lf = glm::length(tf);
                if (lf > 1e-6f) tang = tf/lf;

                int ix = int((pFwd.x - (center.x-maxDim))/ (2*maxDim) * w);
                int iy = int((pFwd.y - (center.y-maxDim*0.5f))/maxDim * h);
                ix = std::max(0, std::min(w-1, ix));
                iy = std::max(0, std::min(h-1, iy));
                acc += g_licData.noiseTex[iy*w+ix] * wgt;
                weightSum += wgt;

                // Назад
                pBwd -= tang * maxDim*0.02f;
                glm::vec3 vb = computeVelocityFieldCPU(pBwd, flowParams);
                glm::vec3 tb = vb - normal * glm::dot(vb, normal);
                float lb = glm::length(tb);
                if (lb > 1e-6f) {
                    // для backward идем против
                }
                int ixb = int((pBwd.x - (center.x-maxDim))/ (2*maxDim) * w);
                int iyb = int((pBwd.y - (center.y-maxDim*0.5f))/maxDim * h);
                ixb = std::max(0, std::min(w-1, ixb));
                iyb = std::max(0, std::min(h-1, iyb));
                acc += g_licData.noiseTex[iyb*w+ixb] * wgt;
                weightSum += wgt;
            }
            if (weightSum > 0) acc /= weightSum;
            else acc = g_licData.noiseTex[y*w+x];
            g_licData.licResult[y*w+x] = acc * strength + g_licData.noiseTex[y*w+x]*(1.0f-strength);
        }
    }
}

glm::vec3 getLICColor(float licValue, const glm::vec3& baseColor) {
    float t = glm::clamp(licValue, 0.0f, 1.0f);
    return baseColor * (0.3f + 0.7f*t);
}

// =====================================================
// Aeroacoustics — Lighthill analogy
// T_ij = ρ v_i v_j + (p - c²ρ)δ_ij - τ_ij
// Источник шума ∝ ∂²T_ij/∂x_i∂x_j
// =====================================================
void computeAeroacousticSources() {
    g_acousticSources.clear();
    const int res = 22;
    const float vinf = std::max(0.05f, glm::length(glm::vec3(flowParams.vx, flowParams.vy, flowParams.vz)));
    const glm::vec3 fdir = glm::normalize(glm::vec3(flowParams.vx, flowParams.vy, flowParams.vz) / vinf);
    glm::vec3 upRef(0.0f, 1.0f, 0.0f);
    if (std::fabs(glm::dot(upRef, fdir)) > 0.92f) upRef = glm::vec3(1.0f, 0.0f, 0.0f);
    const glm::vec3 uAx = glm::normalize(glm::cross(fdir, upRef));
    const glm::vec3 vAx = glm::normalize(glm::cross(uAx, fdir));
    const float lRef = std::max(0.05f, maxDim);
    const float eps = lRef * 0.025f;
    const float rho = std::max(1e-3f, airDensity);
    const float normScale = std::max(1e-4f, rho * vinf * vinf * (vinf / lRef));

    auto hash01 = [](int a, int b, int c, int salt) -> float {
        unsigned int h = (unsigned int)(a * 73856093 ^ b * 19349663 ^ c * 83492791 ^ salt * 2654435761u);
        h ^= h >> 13; h *= 0x5bd1e995u; h ^= h >> 15;
        return (float)(h & 0xFFFFu) / 65535.0f;
    };

    #ifdef _OPENMP
    #pragma omp parallel
    {
        std::vector<AcousticSource> local;
        #pragma omp for nowait
        for (int k = 0; k < res; ++k) {
            for (int j = 0; j < res; ++j) {
                for (int i = 0; i < res; ++i) {
                    const float fa = ((float)i + 0.15f + 0.7f * hash01(i, j, k, 1)) / (float)res;
                    const float fu = ((float)j + 0.15f + 0.7f * hash01(i, j, k, 2)) / (float)res - 0.5f;
                    const float fv = ((float)k + 0.15f + 0.7f * hash01(i, j, k, 3)) / (float)res - 0.5f;
                    const float along = (-0.55f + 2.55f * fa) * lRef;
                    const glm::vec3 pos = center + fdir * along + uAx * (fu * 1.4f * lRef) + vAx * (fv * 1.4f * lRef);
                    if (!g_distanceField.empty() && sampleSDFCPU(pos) < lRef * 0.04f) continue;

                    glm::vec3 v = computeVelocityFieldCPU(pos, flowParams);
                    float vMag = glm::length(v);
                    glm::vec3 dux = (computeVelocityFieldCPU(pos + glm::vec3(eps,0,0), flowParams) -
                                     computeVelocityFieldCPU(pos - glm::vec3(eps,0,0), flowParams)) / (2.0f * eps);
                    glm::vec3 duy = (computeVelocityFieldCPU(pos + glm::vec3(0,eps,0), flowParams) -
                                     computeVelocityFieldCPU(pos - glm::vec3(0,eps,0), flowParams)) / (2.0f * eps);
                    glm::vec3 duz = (computeVelocityFieldCPU(pos + glm::vec3(0,0,eps), flowParams) -
                                     computeVelocityFieldCPU(pos - glm::vec3(0,0,eps), flowParams)) / (2.0f * eps);

                    // Вихрево-сдвиговый критерий диполя/квадруполя Лайтхилла (Curl + Strain),
                    // нормированный на динамический масштаб потока.
                    const float wx = duy.z - duz.y, wy = duz.x - dux.z, wz = dux.y - duy.x;
                    const float vortMag = std::sqrt(wx*wx + wy*wy + wz*wz);
                    const float gradMag = std::sqrt(glm::dot(dux, dux) + glm::dot(duy, duy) + glm::dot(duz, duz));
                    const float intensity = (rho * vMag * vMag * (0.65f * vortMag + 0.35f * gradMag)) / normScale;

                    if (intensity > 0.35f) {
                        AcousticSource src;
                        src.position = pos;
                        src.intensity = intensity;
                        src.frequency = vMag / (lRef * 0.15f + 0.01f);
                        src.direction = vMag > 1e-6f ? v / vMag : fdir;
                        local.push_back(src);
                    }
                }
            }
        }
        #pragma omp critical
        g_acousticSources.insert(g_acousticSources.end(), local.begin(), local.end());
    }
    #else
    for (int k = 0; k < res; ++k) {
        for (int j = 0; j < res; ++j) {
            for (int i = 0; i < res; ++i) {
                const float fa = ((float)i + 0.15f + 0.7f * hash01(i, j, k, 1)) / (float)res;
                const float fu = ((float)j + 0.15f + 0.7f * hash01(i, j, k, 2)) / (float)res - 0.5f;
                const float fv = ((float)k + 0.15f + 0.7f * hash01(i, j, k, 3)) / (float)res - 0.5f;
                const float along = (-0.55f + 2.55f * fa) * lRef;
                const glm::vec3 pos = center + fdir * along + uAx * (fu * 1.4f * lRef) + vAx * (fv * 1.4f * lRef);
                if (!g_distanceField.empty() && sampleSDFCPU(pos) < lRef * 0.04f) continue;

                glm::vec3 v = computeVelocityFieldCPU(pos, flowParams);
                float vMag = glm::length(v);
                glm::vec3 dux = (computeVelocityFieldCPU(pos + glm::vec3(eps,0,0), flowParams) -
                                 computeVelocityFieldCPU(pos - glm::vec3(eps,0,0), flowParams)) / (2.0f * eps);
                glm::vec3 duy = (computeVelocityFieldCPU(pos + glm::vec3(0,eps,0), flowParams) -
                                 computeVelocityFieldCPU(pos - glm::vec3(0,eps,0), flowParams)) / (2.0f * eps);
                glm::vec3 duz = (computeVelocityFieldCPU(pos + glm::vec3(0,0,eps), flowParams) -
                                 computeVelocityFieldCPU(pos - glm::vec3(0,0,eps), flowParams)) / (2.0f * eps);
                const float wx = duy.z - duz.y, wy = duz.x - dux.z, wz = dux.y - duy.x;
                const float vortMag = std::sqrt(wx*wx + wy*wy + wz*wz);
                const float gradMag = std::sqrt(glm::dot(dux, dux) + glm::dot(duy, duy) + glm::dot(duz, duz));
                const float intensity = (rho * vMag * vMag * (0.65f * vortMag + 0.35f * gradMag)) / normScale;

                if (intensity > 0.35f) {
                    AcousticSource src;
                    src.position = pos;
                    src.intensity = intensity;
                    src.frequency = vMag / (lRef * 0.15f + 0.01f);
                    src.direction = vMag > 1e-6f ? v / vMag : fdir;
                    g_acousticSources.push_back(src);
                }
            }
        }
    }
    #endif

    // Сортируем по интенсивности
    std::sort(g_acousticSources.begin(), g_acousticSources.end(), [](const AcousticSource& a, const AcousticSource& b){ return a.intensity > b.intensity; });
    if (g_acousticSources.size() > 100) g_acousticSources.resize(100);
}

float computeAcousticIntensity(const glm::vec3& pos) {
    float total = 0.0f;
    for (auto& src : g_acousticSources) {
        float dist = glm::length(pos - src.position);
        if (dist < 1e-3f) dist = 1e-3f;
        // Интенсивность убывает как 1/r²
        total += src.intensity / (dist*dist + 0.01f);
    }
    return total;
}

glm::vec3 getAcousticColor(float intensity) {
    float t = glm::clamp(intensity * 0.1f, 0.0f, 1.0f);
    // От синего (тихо) к красному (громко)
    if (t < 0.5f) {
        float k = t*2.0f;
        return glm::vec3(k*0.5f, k*0.5f, 0.5f+0.5f*k);
    } else {
        float k = (t-0.5f)*2.0f;
        return glm::vec3(0.5f+0.5f*k, 0.5f-k*0.3f, 1.0f-k);
    }
}

// =====================================================
// Temperature — нагрев от сжатия
// T0/T = 1 + (γ-1)/2 M², T2/T1 через скачок
// =====================================================
float computeTemperatureAt(const glm::vec3& pos, float mach, float pressureRatio) {
    const float gamma = 1.4f;
    float T_inf = airTemperature;
    // Адиабатический нагрев торможения
    float T0 = T_inf * (1.0f + (gamma-1.0f)/2.0f * mach*mach);
    // Если есть скачок, дополнительный нагрев
    float T = T0;
    if (pressureRatio > 1.0f) {
        // Через скачок T2/T1 уже учтено в pressureRatio/rhoRatio, упрощенно
        T *= (1.0f + (pressureRatio-1.0f)*0.2f);
    }
    // Вблизи поверхности — нагрев от трения
    float sdf = sampleSDFCPU(pos);
    if (sdf < maxDim*0.2f && sdf > 0) {
        float frictionHeating = (1.0f - sdf/(maxDim*0.2f)) * mach*mach * 5.0f;
        T += frictionHeating;
    }
    return T;
}

glm::vec3 getTemperatureColor(float temp, float tempInf) {
    float delta = temp - tempInf;
    float t = glm::clamp(delta / 50.0f, 0.0f, 1.0f); // 0-50K нагрев
    if (t < 0.25f) {
        float k = t/0.25f;
        return glm::vec3(0.0f, 0.2f*k, 0.8f+0.2f*k);
    } else if (t < 0.5f) {
        float k = (t-0.25f)/0.25f;
        return glm::vec3(k*0.8f, 0.2f+0.5f*k, 1.0f-k*0.5f);
    } else if (t < 0.75f) {
        float k = (t-0.5f)/0.25f;
        return glm::vec3(0.8f+0.2f*k, 0.7f+0.2f*k, 0.5f-k*0.5f);
    } else {
        float k = (t-0.75f)/0.25f;
        return glm::vec3(1.0f, 0.9f-k*0.4f, k*0.3f);
    }
}

// =====================================================
// Streaklines — линии, выпущенные из одной точки в разное время
// =====================================================
void initStreaklines() {
    g_streaklines.clear();
    g_streaklines.resize(aeroSmokeInjectors);
}

void updateStreaklines(float dt) {
    if ((int)g_streaklines.size() != aeroSmokeInjectors) initStreaklines();
    if (g_streaklines.empty()) return;

    const bool needSeed = (g_streaklines[0].size() <= 1);
    const int subPasses = needSeed ? 16 : 1;
    const float stepDt = needSeed ? std::max(dt, 0.025f) : dt;

    glm::vec3 flowDir = glm::vec3(flowParams.vx, flowParams.vy, flowParams.vz);
    float fl = glm::length(flowDir);
    if (fl < 1e-6f) flowDir = glm::vec3(1,0,0); else flowDir /= fl;
    glm::vec3 base = center - flowDir * maxDim * 1.0f;
    const bool useLbmVel = (lbmParams.enabled && lbmInitialized);

    for (int pass = 0; pass < subPasses; ++pass) {
        // Добавляем новые точки
        for (int inj=0; inj<aeroSmokeInjectors; ++inj) {
            float yOff = (inj - aeroSmokeInjectors/2) * 0.2f * maxDim;
            glm::vec3 injectPos = base + glm::vec3(0, yOff, 0);
            StreakPoint pt;
            pt.pos = injectPos;
            pt.age = 0;
            pt.injectorId = inj;
            g_streaklines[inj].push_back(pt);
        }

        // Адвектирование
        #ifdef _OPENMP
        #pragma omp parallel for
        #endif
        for (int inj=0; inj<(int)g_streaklines.size(); ++inj) {
            for (auto& pt : g_streaklines[inj]) {
                glm::vec3 v = useLbmVel ? getLBMVelocityWorld(pt.pos) : computeVelocityFieldCPU(pt.pos, flowParams);
                pt.pos += v * stepDt;
                pt.age += stepDt;
            }
            // Удаляем старые
            auto& line = g_streaklines[inj];
            line.erase(std::remove_if(line.begin(), line.end(), [](const StreakPoint& p){
                return p.age > 10.0f || glm::length(p.pos - center) > maxDim*5.0f;
            }), line.end());
            // Ограничиваем историю
            if ((int)line.size() > aeroStreakHistory) {
                line.erase(line.begin(), line.begin() + (line.size() - aeroStreakHistory));
            }
        }
    }
}

void clearStreaklines() {
    for (auto& line : g_streaklines) line.clear();
}

// =====================================================
// Init/Shutdown all
// =====================================================
void initInterestingFeatures() {
    std::cout << "[Interesting] Init " << AEROS_VERSION_STRING << " — schlieren, smoke, shocks, vortex, flight, LIC, acoustic" << std::endl;
    initSmokeTunnel();
    initStreaklines();
    initFlightDynamics();
    initLIC(256, 256);
    if (!g_vertices.empty()) {
        if (aeroShowVortexTubes) extractVortexCores();
        if (aeroShowAeroAcoustic) computeAeroacousticSources();
    }
}

void shutdownInterestingFeatures() {
    shutdownSmokeTunnel();
    g_vortexCores.clear();
    g_acousticSources.clear();
    g_streaklines.clear();
    g_licData.noiseTex.clear();
    g_licData.licResult.clear();
}

void updateInterestingFeatures(float dt) {
    auto t0 = std::chrono::high_resolution_clock::now();
    if (aeroVolumetricEnabled) updateSmokeTunnel(dt);
    if (aeroShowStreaklines) updateStreaklines(dt);
    if (aeroFlightMode) {
        // flight update needs forces — called from forces.cpp
    }
    // Периодически обновляем тяжелые вычисления только при изменении состояния
    // (модели, шага LBM или параметров потока) — иначе на крупном STL 24^3×6
    // оценок поля крутятся каждую секунду вхолостую.
    static float accum = 0;
    static int s_lastStep = -1;
    static int s_lastVerts = -1;
    static float s_lastSpeed = -1.0f;
    static float s_lastAz = 9999.0f;
    static float s_lastEl = 9999.0f;
    static int s_lastTubeCount = -1;
    static float s_lastTubeRadius = -1.0f;
    accum += dt;
    if (accum > 1.0f && !g_vertices.empty()) {
        accum = 0;
        const bool dirty = (s_lastVerts != modelVertexCount) ||
                           (lbmInitialized && s_lastStep != lbmCurrentStep) ||
                           std::fabs(s_lastSpeed - flowSpeed) > 1e-3f ||
                           std::fabs(s_lastAz - flowAzimuth) > 1e-2f ||
                           std::fabs(s_lastEl - flowElevation) > 1e-2f ||
                           s_lastTubeCount != aeroVortexTubeCount ||
                           std::fabs(s_lastTubeRadius - aeroVortexTubeRadius) > 1e-5f;
        if (dirty) {
            if (aeroShowVortexTubes) extractVortexCores();
            if (aeroShowAeroAcoustic) computeAeroacousticSources();
            s_lastStep = lbmInitialized ? lbmCurrentStep : -1;
            s_lastVerts = modelVertexCount;
            s_lastSpeed = flowSpeed;
            s_lastAz = flowAzimuth;
            s_lastEl = flowElevation;
            s_lastTubeCount = aeroVortexTubeCount;
            s_lastTubeRadius = aeroVortexTubeRadius;
        }
    }
    auto t1 = std::chrono::high_resolution_clock::now();
    g_perfInterestingMs = std::chrono::duration<float, std::milli>(t1-t0).count();
}

void buildInterestingRenderBuffers(std::vector<float>& smokePos,
                                   std::vector<float>& smokeCol,
                                   std::vector<float>& vortexLineVerts,
                                   std::vector<float>& streakLineVerts,
                                   std::vector<float>& acousticPos,
                                   std::vector<float>& acousticCol) {
    smokePos.clear();
    smokeCol.clear();
    vortexLineVerts.clear();
    streakLineVerts.clear();
    acousticPos.clear();
    acousticCol.clear();

    if (aeroVolumetricEnabled && !g_smokeParticles.empty()) {
        const float op = glm::clamp(aeroSmokeOpacity, 0.05f, 1.0f);
        smokePos.reserve(g_smokeParticles.size() * 3);
        smokeCol.reserve(g_smokeParticles.size() * 3);
        for (const auto& p : g_smokeParticles) {
            if (!std::isfinite(p.pos.x) || !std::isfinite(p.pos.y) || !std::isfinite(p.pos.z)) continue;
            float fade = glm::clamp(p.density * op, 0.0f, 1.0f);
            if (fade < 0.01f) continue;
            smokePos.push_back(p.pos.x);
            smokePos.push_back(p.pos.y);
            smokePos.push_back(p.pos.z);
            smokeCol.push_back(0.75f * fade + 0.15f);
            smokeCol.push_back(0.85f * fade + 0.15f);
            smokeCol.push_back(0.95f * fade + 0.05f);
        }
    }

    if (aeroShowVortexTubes && !g_vortexCores.empty()) {
        for (const auto& vc : g_vortexCores) {
            if (vc.linePoints.size() < 2) continue;
            glm::vec3 col = getVortexTubeColor(vc.helicity, vc.strength);
            for (size_t i = 0; i + 1 < vc.linePoints.size(); ++i) {
                const glm::vec3& a = vc.linePoints[i];
                const glm::vec3& b = vc.linePoints[i + 1];
                if (!std::isfinite(a.x) || !std::isfinite(b.x)) continue;
                vortexLineVerts.push_back(a.x); vortexLineVerts.push_back(a.y); vortexLineVerts.push_back(a.z);
                vortexLineVerts.push_back(col.r); vortexLineVerts.push_back(col.g); vortexLineVerts.push_back(col.b);
                vortexLineVerts.push_back(b.x); vortexLineVerts.push_back(b.y); vortexLineVerts.push_back(b.z);
                vortexLineVerts.push_back(col.r); vortexLineVerts.push_back(col.g); vortexLineVerts.push_back(col.b);
            }
        }
    }

    if (aeroShowStreaklines && !g_streaklines.empty()) {
        static const glm::vec3 palette[6] = {
            glm::vec3(0.2f, 0.9f, 1.0f),
            glm::vec3(1.0f, 0.75f, 0.2f),
            glm::vec3(0.4f, 1.0f, 0.5f),
            glm::vec3(1.0f, 0.35f, 0.75f),
            glm::vec3(0.6f, 0.7f, 1.0f),
            glm::vec3(1.0f, 0.5f, 0.25f)
        };
        for (size_t inj = 0; inj < g_streaklines.size(); ++inj) {
            const auto& line = g_streaklines[inj];
            if (line.size() < 2) continue;
            const glm::vec3 baseCol = palette[inj % 6];
            for (size_t i = 0; i + 1 < line.size(); ++i) {
                const glm::vec3& a = line[i].pos;
                const glm::vec3& b = line[i + 1].pos;
                if (!std::isfinite(a.x) || !std::isfinite(b.x)) continue;
                float ageFade = glm::clamp(1.0f - line[i].age * 0.1f, 0.2f, 1.0f);
                glm::vec3 col = baseCol * ageFade;
                streakLineVerts.push_back(a.x); streakLineVerts.push_back(a.y); streakLineVerts.push_back(a.z);
                streakLineVerts.push_back(col.r); streakLineVerts.push_back(col.g); streakLineVerts.push_back(col.b);
                streakLineVerts.push_back(b.x); streakLineVerts.push_back(b.y); streakLineVerts.push_back(b.z);
                streakLineVerts.push_back(col.r); streakLineVerts.push_back(col.g); streakLineVerts.push_back(col.b);
            }
        }
    }

    if (aeroShowAeroAcoustic && !g_acousticSources.empty()) {
        acousticPos.reserve(g_acousticSources.size() * 3);
        acousticCol.reserve(g_acousticSources.size() * 3);
        for (const auto& s : g_acousticSources) {
            if (!std::isfinite(s.position.x)) continue;
            glm::vec3 col = getAcousticColor(s.intensity);
            acousticPos.push_back(s.position.x);
            acousticPos.push_back(s.position.y);
            acousticPos.push_back(s.position.z);
            acousticCol.push_back(col.r);
            acousticCol.push_back(col.g);
            acousticCol.push_back(col.b);
        }
    }
}
