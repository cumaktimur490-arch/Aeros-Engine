#pragma once
// =====================================================
// Camera Orbit Benchmark — чистый 3D-облёт вокруг модели.
//
// Меняет ТОЛЬКО положение и ориентацию камеры (азимут 0..360° и плавный
// проход по углу возвышения, чтобы осмотреть модель со всех сторон),
// не затрагивая параметры потока, частицы и шаг решателя LBM.
// Собирает покадровое время (мс) и считает Avg FPS, 1% Low FPS, P95/Min/Max ms.
// =====================================================

#include <glm/glm.hpp>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <string>
#include <vector>

struct CameraBenchmarkSummary {
    int    frames = 0;
    double totalSec = 0.0;
    double avgMs = 0.0;
    double minMs = 0.0;
    double maxMs = 0.0;
    double p95Ms = 0.0;
    double avgFps = 0.0;
    double onePercentLowFps = 0.0;
    double minFps = 0.0;
    double maxFps = 0.0;
};

struct CameraOrbitBenchmark {
    // Настройки прогона
    bool  active = false;
    bool  freezeFlow = true;          // замораживает физику/поток на время облёта
    int   targetTurns = 2;            // 0 = бесконечный цикл до остановки
    float speedDegPerSec = 90.0f;     // градусов по азимуту в секунду
    float elevAmpDeg = 28.0f;         // вертикальный размах (облёт сверху/снизу)
    float elevBaseDeg = 10.0f;        // базовый угол возвышения
    float distScale = 2.4f;           // дистанция в долях maxDim
    bool  restoreCameraOnStop = true;
    bool  autoExitOnFinish = false;   // для --cam-bench CLI
    bool  finished = false;

    // Состояние активного прогона
    double elapsedSec = 0.0;
    float  startAzimuthDeg = 0.0f;
    float  currentAzimuthDeg = 0.0f;
    float  currentElevDeg = 0.0f;
    bool   warmupPending = false;     // пропускаем 1-й кадр при замере ms
    std::vector<float> frameMsHistory;
    std::vector<float> sampleAzimuthDeg;
    std::vector<float> sampleElevDeg;
    std::string lastCsvPath;

    // Исходная камера для восстановления после остановки
    bool      hasSavedCamera = false;
    glm::vec3 savedPos = glm::vec3(0.0f, 0.0f, 3.0f);
    glm::vec3 savedFront = glm::vec3(0.0f, 0.0f, -1.0f);
    glm::vec3 savedUp = glm::vec3(0.0f, 1.0f, 0.0f);
    float     savedYaw = -90.0f;
    float     savedPitch = 0.0f;
    float     savedFov = 45.0f;

    void start(const glm::vec3& curPos, const glm::vec3& curFront, const glm::vec3& curUp,
               float curYaw, float curPitch, float curFov, const glm::vec3& modelCenter) {
        savedPos = curPos;
        savedFront = curFront;
        savedUp = curUp;
        savedYaw = curYaw;
        savedPitch = curPitch;
        savedFov = curFov;
        hasSavedCamera = true;

        // Начальный азимут берём от текущего вектора "центр -> камера",
        // чтобы старт облёта не делал лишнего скачка по горизонтали.
        glm::vec3 rel = curPos - modelCenter;
        float azRad = (std::fabs(rel.x) + std::fabs(rel.z) > 1e-4f)
                          ? std::atan2(rel.z, rel.x)
                          : 0.0f;
        startAzimuthDeg = glm::degrees(azRad);
        currentAzimuthDeg = startAzimuthDeg;
        currentElevDeg = elevBaseDeg;
        elapsedSec = 0.0;
        finished = false;
        warmupPending = true;
        frameMsHistory.clear();
        sampleAzimuthDeg.clear();
        sampleElevDeg.clear();
        lastCsvPath.clear();
        active = true;
    }

    void restoreCamera(glm::vec3& outPos, glm::vec3& outFront, glm::vec3& outUp,
                       float& outYaw, float& outPitch, float& outFov) const {
        if (!hasSavedCamera) return;
        outPos = savedPos;
        outFront = savedFront;
        outUp = savedUp;
        outYaw = savedYaw;
        outPitch = savedPitch;
        outFov = savedFov;
    }

    void stop(glm::vec3& outPos, glm::vec3& outFront, glm::vec3& outUp,
              float& outYaw, float& outPitch, float& outFov) {
        active = false;
        if (restoreCameraOnStop) {
            restoreCamera(outPos, outFront, outUp, outYaw, outPitch, outFov);
        }
    }

    static void computeOrbitPose(const glm::vec3& modelCenter, float modelMaxDim,
                                 float azDeg, float elDeg, float distMul,
                                 glm::vec3& outPos, glm::vec3& outFront, glm::vec3& outUp,
                                 float& outYaw, float& outPitch) {
        const float dim = (std::isfinite(modelMaxDim) && modelMaxDim > 1e-4f) ? modelMaxDim : 1.0f;
        const float r = dim * std::max(0.5f, distMul);
        const float elClamped = std::max(-82.0f, std::min(82.0f, elDeg));
        const float azRad = glm::radians(azDeg);
        const float elRad = glm::radians(elClamped);

        const float cosEl = std::cos(elRad);
        const glm::vec3 offset(r * cosEl * std::cos(azRad),
                               r * std::sin(elRad),
                               r * cosEl * std::sin(azRad));
        outPos = modelCenter + offset;

        glm::vec3 toCenter = modelCenter - outPos;
        const float len = glm::length(toCenter);
        outFront = (len > 1e-6f && std::isfinite(len)) ? (toCenter / len) : glm::vec3(0.0f, 0.0f, -1.0f);

        const glm::vec3 worldUp(0.0f, 1.0f, 0.0f);
        glm::vec3 right = glm::cross(outFront, worldUp);
        const float rLen = glm::length(right);
        right = (rLen > 1e-5f && std::isfinite(rLen)) ? (right / rLen) : glm::vec3(1.0f, 0.0f, 0.0f);
        glm::vec3 up = glm::cross(right, outFront);
        const float uLen = glm::length(up);
        outUp = (uLen > 1e-5f && std::isfinite(uLen)) ? (up / uLen) : worldUp;

        outPitch = glm::degrees(std::asin(std::max(-1.0f, std::min(1.0f, outFront.y))));
        outYaw = glm::degrees(std::atan2(outFront.z, outFront.x));
    }

    // Шаг бенчмарка на один кадр. Возвращает true в кадр завершения фиксированного прогона.
    bool step(float dtSec, const glm::vec3& modelCenter, float modelMaxDim,
              glm::vec3& outPos, glm::vec3& outFront, glm::vec3& outUp,
              float& outYaw, float& outPitch, float& outFov) {
        if (!active) return false;

        const float rawDt = (std::isfinite(dtSec) && dtSec > 1e-6f) ? dtSec : 0.016f;
        const float motionDt = std::min(rawDt, 0.1f);
        const float speed = std::max(5.0f, std::min(720.0f, speedDegPerSec));
        const float amp = std::max(0.0f, std::min(70.0f, elevAmpDeg));

        if (warmupPending) {
            warmupPending = false;
            currentAzimuthDeg = startAzimuthDeg;
            currentElevDeg = std::max(-82.0f, std::min(82.0f, elevBaseDeg));
            computeOrbitPose(modelCenter, modelMaxDim, currentAzimuthDeg, currentElevDeg, distScale,
                             outPos, outFront, outUp, outYaw, outPitch);
            return false;
        }

        elapsedSec += (double)motionDt;
        const double traveledDeg = elapsedSec * (double)speed;
        const double progressTurns = traveledDeg / 360.0;

        currentAzimuthDeg = startAzimuthDeg + (float)traveledDeg;
        // Частота 1.5 волны на оборот позволяет за 1-2 круга осмотреть модель и с боков, и сверху/снизу
        const float wave = std::sin((float)(progressTurns * 2.0 * 3.14159265358979323846 * 1.5));
        currentElevDeg = std::max(-82.0f, std::min(82.0f, elevBaseDeg + amp * wave));

        frameMsHistory.push_back(rawDt * 1000.0f);
        sampleAzimuthDeg.push_back(currentAzimuthDeg);
        sampleElevDeg.push_back(currentElevDeg);

        computeOrbitPose(modelCenter, modelMaxDim, currentAzimuthDeg, currentElevDeg, distScale,
                         outPos, outFront, outUp, outYaw, outPitch);

        if (targetTurns > 0 && progressTurns >= (double)targetTurns) {
            finished = true;
            active = false;
            if (restoreCameraOnStop && !autoExitOnFinish) {
                restoreCamera(outPos, outFront, outUp, outYaw, outPitch, outFov);
            }
            return true;
        }
        return false;
    }

    float progressRatio() const {
        if (targetTurns <= 0) return 0.0f;
        const double done = (double)(currentAzimuthDeg - startAzimuthDeg) / (360.0 * (double)targetTurns);
        if (done < 0.0) return 0.0f;
        if (done > 1.0) return 1.0f;
        return (float)done;
    }

    bool hasResult() const { return !frameMsHistory.empty(); }

    CameraBenchmarkSummary computeSummary() const {
        CameraBenchmarkSummary s;
        if (frameMsHistory.empty()) return s;

        std::vector<float> sorted = frameMsHistory;
        std::sort(sorted.begin(), sorted.end());

        double sumMs = 0.0;
        for (float v : sorted) sumMs += (double)v;

        const int n = (int)sorted.size();
        s.frames = n;
        s.totalSec = sumMs / 1000.0;
        s.avgMs = sumMs / (double)n;
        s.minMs = (double)sorted.front();
        s.maxMs = (double)sorted.back();

        const size_t idx95 = std::min(sorted.size() - 1, (size_t)std::floor(0.95 * (double)(n - 1)));
        s.p95Ms = (double)sorted[idx95];

        s.avgFps = (s.avgMs > 1e-6) ? (1000.0 / s.avgMs) : 0.0;
        s.maxFps = (s.minMs > 1e-6) ? (1000.0 / s.minMs) : 0.0;
        s.minFps = (s.maxMs > 1e-6) ? (1000.0 / s.maxMs) : 0.0;

        // 1% Low FPS: среднее по худшим 1% кадров (хвост отсортированного массива)
        const int tailCount = std::max(1, (int)std::ceil(0.01 * (double)n));
        double tailSumMs = 0.0;
        for (int i = n - tailCount; i < n; ++i) tailSumMs += (double)sorted[(size_t)i];
        const double tailAvgMs = tailSumMs / (double)tailCount;
        s.onePercentLowFps = (tailAvgMs > 1e-6) ? (1000.0 / tailAvgMs) : 0.0;
        return s;
    }

    bool saveCsv(const std::string& path, const char* rendererName) {
        if (frameMsHistory.empty()) return false;
        std::ofstream f(path);
        if (!f.is_open()) return false;

        const CameraBenchmarkSummary s = computeSummary();
        f << "# Aeros Engine Camera Orbit Benchmark\n";
        f << "# renderer=" << (rendererName ? rendererName : "unknown")
          << ", freeze_flow=" << (freezeFlow ? 1 : 0)
          << ", turns=" << targetTurns
          << ", speed_deg_s=" << speedDegPerSec
          << ", elev_amp_deg=" << elevAmpDeg
          << ", dist_scale=" << distScale << "\n";
        f << "# frames=" << s.frames
          << ", total_s=" << s.totalSec
          << ", avg_fps=" << s.avgFps
          << ", low1pct_fps=" << s.onePercentLowFps
          << ", avg_ms=" << s.avgMs
          << ", p95_ms=" << s.p95Ms
          << ", min_ms=" << s.minMs
          << ", max_ms=" << s.maxMs << "\n";
        f << "frame,dt_ms,fps,azimuth_deg,elev_deg\n";
        for (size_t i = 0; i < frameMsHistory.size(); ++i) {
            const float ms = frameMsHistory[i];
            const float fps = (ms > 1e-4f) ? (1000.0f / ms) : 0.0f;
            const float az = (i < sampleAzimuthDeg.size()) ? sampleAzimuthDeg[i] : 0.0f;
            const float el = (i < sampleElevDeg.size()) ? sampleElevDeg[i] : 0.0f;
            f << i << "," << ms << "," << fps << "," << az << "," << el << "\n";
        }
        lastCsvPath = path;
        return true;
    }
};

inline CameraOrbitBenchmark& cameraOrbitBench() {
    static CameraOrbitBenchmark b;
    return b;
}
