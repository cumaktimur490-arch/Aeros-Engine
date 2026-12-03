// =====================================================
// Aeros Engine — асинхронный рабочий поток LBM и цикл updateLBM().
// =====================================================
#include "lbm_internal.h"

using namespace aeros_lbm_detail;

namespace aeros_lbm_detail {
LBMFieldState s_workerState;
LBMFieldState s_readySnap;
LBMFieldState s_recycleSnap;
std::mutex s_snapMtx;
std::mutex s_asyncMtx;
std::condition_variable s_asyncCV;
std::thread s_asyncThread;
std::atomic<bool> s_asyncStop{false};
std::atomic<bool> s_asyncRunning{false};
int s_asyncPendingSteps = 0;
} // namespace aeros_lbm_detail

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

