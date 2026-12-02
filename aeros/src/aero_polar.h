#ifndef AEROS_POLAR_H
#define AEROS_POLAR_H
// =====================================================
// Aeros Engine v1.47.0 — Automated Alpha Polar Sweep (Cl/Cd vs Alpha)
// Header-only LBM sweep driver + CSV exporter without OpenGL/ImGui deps.
// =====================================================

#include "globals.h"
#include "lbm.h"
#include "atmosphere.h"

#include <algorithm>
#include <cmath>
#include <fstream>
#include <string>
#include <vector>

struct AeroPolarPoint {
    float alphaDeg = 0.0f;
    float cd = 0.0f;
    float cl = 0.0f;
    float clCd = 0.0f;
    int steps = 0;
    bool converged = false;
};

struct AeroPolarConfig {
    float alphaMin = -4.0f;
    float alphaMax = 12.0f;
    float alphaStep = 4.0f;
    int maxStepsPerAlpha = 400;
    int stepChunk = 20;
    bool resetEachAngle = true;
};

struct AeroPolarState {
    bool running = false;
    int currentIdx = 0;
    int stepsAtCurrent = 0;
    float savedElevation = 0.0f;
    bool savedLbmEnabled = false;
    bool savedAutoStop = false;
    AeroPolarConfig cfg;
    std::vector<float> alphas;
    std::vector<AeroPolarPoint> points;
    std::string status = "Idle";
};

inline AeroPolarState& aeroPolarState() {
    static AeroPolarState s;
    return s;
}

inline void aeroPolarSampleCdCl(float& outCd, float& outCl) {
    outCd = 0.0f;
    outCl = 0.0f;
    if (!lbmInitialized) return;
    glm::vec3 fN(0.0f);
    if (!lbmControlVolumeForceWorld(&fN) && !lbmMomentumExchangeForceWorld(&fN)) return;
    const float rhoPhys = (std::isfinite(airDensity) && airDensity > 0.01f) ? airDensity : 1.225f;
    const float vInf = (std::isfinite(flowSpeed) && flowSpeed > 0.01f) ? flowSpeed : 1.0f;
    const float refA = (std::isfinite(aeroRefArea) && aeroRefArea > 1e-6f) ? aeroRefArea : 1.0f;
    const float q = 0.5f * rhoPhys * vInf * vInf * refA;
    if (!(q > 1e-9f)) return;

    const float az = glm::radians(flowAzimuth);
    const float el = glm::radians(flowElevation);
    glm::vec3 fd(std::cos(el) * std::cos(az), std::sin(el), std::cos(el) * std::sin(az));
    const float fdLen = glm::length(fd);
    fd = (fdLen > 1e-6f) ? (fd / fdLen) : glm::vec3(1.0f, 0.0f, 0.0f);
    const glm::vec3 worldUp(0.0f, 1.0f, 0.0f);
    glm::vec3 liftDir = worldUp - fd * glm::dot(worldUp, fd);
    const float ldLen = glm::length(liftDir);
    liftDir = (ldLen > 1e-6f) ? (liftDir / ldLen) : glm::vec3(0.0f, 1.0f, 0.0f);

    const float cd = glm::dot(fN, fd) / q;
    const float cl = glm::dot(fN, liftDir) / q;
    outCd = std::isfinite(cd) ? cd : 0.0f;
    outCl = std::isfinite(cl) ? cl : 0.0f;
}

inline void aeroPolarCancel() {
    AeroPolarState& s = aeroPolarState();
    if (!s.running) return;
    s.running = false;
    flowElevation = s.savedElevation;
    lbmParams.enabled = s.savedLbmEnabled;
    lbmParams.autoStopOnCd = s.savedAutoStop;
    updateFlowParams();
    s.status = "Cancelled";
}

inline bool aeroPolarStart(const AeroPolarConfig& cfg) {
    AeroPolarState& s = aeroPolarState();
    if (s.running) return false;
    if (cfg.alphaStep <= 0.05f || cfg.alphaMax < cfg.alphaMin - 1e-4f) {
        s.status = "Invalid alpha range";
        return false;
    }
    std::vector<float> alphas;
    for (float a = cfg.alphaMin; a <= cfg.alphaMax + 1e-3f; a += cfg.alphaStep) {
        alphas.push_back(a);
        if (alphas.size() >= 128) break;
    }
    if (alphas.empty()) {
        s.status = "Empty alpha sweep";
        return false;
    }

    s.cfg = cfg;
    s.cfg.maxStepsPerAlpha = std::max(10, cfg.maxStepsPerAlpha);
    s.cfg.stepChunk = std::max(1, std::min(cfg.stepChunk, s.cfg.maxStepsPerAlpha));
    s.alphas = std::move(alphas);
    s.points.clear();
    s.currentIdx = 0;
    s.stepsAtCurrent = 0;
    s.savedElevation = flowElevation;
    s.savedLbmEnabled = lbmParams.enabled;
    s.savedAutoStop = lbmParams.autoStopOnCd;

    lbmParams.enabled = true;
    lbmParams.autoStopOnCd = true;
    flowElevation = s.alphas[0];
    updateFlowParams();
    if (!lbmInitialized || s.cfg.resetEachAngle) {
        resetLBM();
    } else {
        lbmConverged = false;
        lbmCdConverged = false;
    }
    if (!lbmInitialized) {
        flowElevation = s.savedElevation;
        lbmParams.enabled = s.savedLbmEnabled;
        lbmParams.autoStopOnCd = s.savedAutoStop;
        updateFlowParams();
        s.status = "LBM init failed (no geometry/domain)";
        return false;
    }
    s.running = true;
    s.status = "Running alpha " + std::to_string((int)std::round(s.alphas[0])) + " deg";
    return true;
}

// Advances the sweep by one chunk (suitable for UI frame loop or headless loop).
// Returns true while sweep is still running, false once finished or idle.
inline bool aeroPolarStepFrame() {
    AeroPolarState& s = aeroPolarState();
    if (!s.running) return false;
    if (s.currentIdx >= (int)s.alphas.size()) {
        s.running = false;
        flowElevation = s.savedElevation;
        lbmParams.enabled = s.savedLbmEnabled;
        lbmParams.autoStopOnCd = s.savedAutoStop;
        updateFlowParams();
        s.status = "Done (" + std::to_string(s.points.size()) + " pts)";
        return false;
    }

    const int remaining = s.cfg.maxStepsPerAlpha - s.stepsAtCurrent;
    const int nSteps = std::max(1, std::min(s.cfg.stepChunk, remaining));
    stepLBMCPU(nSteps);
    s.stepsAtCurrent += nSteps;

    const bool autoStopped = lbmEvaluateAutoStopCd();
    if (autoStopped || s.stepsAtCurrent >= s.cfg.maxStepsPerAlpha) {
        AeroPolarPoint pt;
        pt.alphaDeg = s.alphas[(size_t)s.currentIdx];
        aeroPolarSampleCdCl(pt.cd, pt.cl);
        pt.clCd = (std::fabs(pt.cd) > 1e-6f) ? (pt.cl / pt.cd) : 0.0f;
        pt.steps = s.stepsAtCurrent;
        pt.converged = autoStopped;
        s.points.push_back(pt);

        ++s.currentIdx;
        s.stepsAtCurrent = 0;
        if (s.currentIdx >= (int)s.alphas.size()) {
            s.running = false;
            flowElevation = s.savedElevation;
            lbmParams.enabled = s.savedLbmEnabled;
            lbmParams.autoStopOnCd = s.savedAutoStop;
            updateFlowParams();
            s.status = "Done (" + std::to_string(s.points.size()) + " pts)";
            return false;
        }
        flowElevation = s.alphas[(size_t)s.currentIdx];
        updateFlowParams();
        if (s.cfg.resetEachAngle) {
            resetLBM();
        } else {
            lbmConverged = false;
            lbmCdConverged = false;
        }
        s.status = "Running alpha " + std::to_string((int)std::round(s.alphas[(size_t)s.currentIdx])) + " deg";
    }
    return true;
}

inline bool aeroPolarRunHeadless(const AeroPolarConfig& cfg) {
    if (!aeroPolarStart(cfg)) return false;
    int guard = 0;
    const int maxIters = (int)aeroPolarState().alphas.size() * (cfg.maxStepsPerAlpha + 10);
    while (aeroPolarStepFrame() && guard++ < maxIters) {}
    return !aeroPolarState().points.empty();
}

inline bool exportAeroPolarCSV(const std::string& path, const std::vector<AeroPolarPoint>& pts) {
    if (pts.empty()) return false;
    std::ofstream f(path, std::ios::trunc);
    if (!f) return false;
    f << "alpha_deg,cd,cl,cl_cd,steps,converged\n";
    for (const AeroPolarPoint& p : pts) {
        f << p.alphaDeg << ',' << p.cd << ',' << p.cl << ',' << p.clCd << ','
          << p.steps << ',' << (p.converged ? 1 : 0) << '\n';
    }
    return f.good();
}

#endif // AEROS_POLAR_H
