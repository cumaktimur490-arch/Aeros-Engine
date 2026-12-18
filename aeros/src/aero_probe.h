#ifndef AEROS_PROBE_H
#define AEROS_PROBE_H
// =====================================================
// Интерактивный 3D-зонд поля потока и 3D-рулетка (Raypicking + Probing + Measure).
// Header-only модуль без зависимостей OpenGL/ImGui.
// =====================================================

#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <vector>

#include "globals.h"
#include "mesh_bvh.h"
#include "flow_field.h"
#include "lbm.h"
#include "atmosphere.h"

struct AeroProbeSample {
    bool      valid        = false;
    bool      hitModel     = false;
    bool      hitSlice     = false;
    int       triIndex     = -1;
    glm::vec3 worldPos{0.0f};
    glm::vec3 normal{0.0f, 1.0f, 0.0f};
    glm::vec3 velocity{0.0f};
    float     speed        = 0.0f;
    float     mach         = 0.0f;
    float     pressurePa   = 0.0f;
    float     cp           = 0.0f;
    float     vorticity    = 0.0f;
    float     qCriterion   = 0.0f;
    float     tke          = 0.0f;
    float     temperatureK = 288.15f;
};

struct AeroMeasureState {
    bool      active     = false;
    bool      hasStart   = false;
    bool      hasEnd     = false;
    glm::vec3 p0{0.0f};
    glm::vec3 p1{0.0f};
    bool      hasHover   = false;
    glm::vec3 hoverPos{0.0f};

    float distance() const {
        if (!hasStart) return 0.0f;
        const glm::vec3 end = hasEnd ? p1 : (hasHover ? hoverPos : p0);
        return glm::length(end - p0);
    }
    glm::vec3 delta() const {
        if (!hasStart) return glm::vec3(0.0f);
        const glm::vec3 end = hasEnd ? p1 : (hasHover ? hoverPos : p0);
        return end - p0;
    }
    void clear() {
        hasStart = false;
        hasEnd = false;
    }
};

struct AeroProbeToolState {
    bool active = false;
    AeroProbeSample hover;
    std::vector<AeroProbeSample> pinned;
};

class AeroSurfacePicker {
public:
    void ensureBuilt(const std::vector<float>& vertices, uint64_t revision) {
        if (cachedRev_ == revision && cachedFloatCount_ == vertices.size() && !bvh_.empty())
            return;
        cachedRev_ = revision;
        cachedFloatCount_ = vertices.size();
        std::vector<meshbvh::Triangle> tris;
        const int nTris = (int)(vertices.size() / 9);
        if (nTris > 0) {
            tris.reserve((size_t)nTris);
            for (int t = 0; t < nTris; ++t) {
                const size_t b = (size_t)t * 9u;
                const glm::vec3 a(vertices[b], vertices[b + 1], vertices[b + 2]);
                const glm::vec3 bpt(vertices[b + 3], vertices[b + 4], vertices[b + 5]);
                const glm::vec3 c(vertices[b + 6], vertices[b + 7], vertices[b + 8]);
                if (!std::isfinite(a.x) || !std::isfinite(a.y) || !std::isfinite(a.z) ||
                    !std::isfinite(bpt.x) || !std::isfinite(bpt.y) || !std::isfinite(bpt.z) ||
                    !std::isfinite(c.x) || !std::isfinite(c.y) || !std::isfinite(c.z))
                    continue;
                meshbvh::Triangle tri = meshbvh::makeTriangle(a, bpt, c, t);
                if (!meshbvh::isDegenerate(tri)) tris.push_back(tri);
            }
        }
        bvh_.build(std::move(tris));
    }

    bool empty() const { return bvh_.empty(); }

    bool raycastModel(const glm::vec3& origin, const glm::vec3& dir,
                      float& outT, glm::vec3& outPoint, glm::vec3& outNormal,
                      int* outTriIndex = nullptr) const {
        return bvh_.raycastClosest(origin, dir, outT, outPoint, outNormal, outTriIndex);
    }

private:
    uint64_t     cachedRev_ = 0xFFFFFFFFFFFFFFFFULL;
    size_t       cachedFloatCount_ = 0;
    meshbvh::BVH bvh_;
};

inline bool aeroBuildScreenRay(float mouseX, float mouseY, float dispW, float dispH,
                               const glm::vec3& camPos, const glm::vec3& camFront,
                               const glm::vec3& camUp, float fovDeg, float sceneMaxDim,
                               glm::vec3& outOrigin, glm::vec3& outDir) {
    if (!(dispW > 1.0f) || !(dispH > 1.0f)) return false;
    const float safeFov = std::clamp(fovDeg, 5.0f, 140.0f);
    const float safeDim = (std::isfinite(sceneMaxDim) && sceneMaxDim > 0.05f) ? sceneMaxDim : 1.0f;
    const float aspect = dispW / dispH;
    const glm::mat4 view = glm::lookAt(camPos, camPos + camFront, camUp);
    const glm::mat4 proj = glm::perspective(glm::radians(safeFov), aspect, 0.05f, safeDim * 50.0f);
    const glm::mat4 invVP = glm::inverse(proj * view);

    const float ndcX = (2.0f * mouseX / dispW) - 1.0f;
    const float ndcY = 1.0f - (2.0f * mouseY / dispH);

    glm::vec4 pNear = invVP * glm::vec4(ndcX, ndcY, -1.0f, 1.0f);
    glm::vec4 pFar  = invVP * glm::vec4(ndcX, ndcY,  1.0f, 1.0f);
    if (std::fabs(pNear.w) < 1e-9f || std::fabs(pFar.w) < 1e-9f) return false;
    pNear /= pNear.w;
    pFar  /= pFar.w;

    const glm::vec3 d = glm::vec3(pFar) - glm::vec3(pNear);
    const float len = glm::length(d);
    if (!(len > 1e-9f) || !std::isfinite(len)) return false;
    outOrigin = glm::vec3(pNear);
    outDir = d / len;
    return true;
}

inline bool aeroProjectWorldToScreen(const glm::vec3& worldPos, float dispW, float dispH,
                                     const glm::vec3& camPos, const glm::vec3& camFront,
                                     const glm::vec3& camUp, float fovDeg, float sceneMaxDim,
                                     float& outX, float& outY) {
    if (!(dispW > 1.0f) || !(dispH > 1.0f)) return false;
    const float safeFov = std::clamp(fovDeg, 5.0f, 140.0f);
    const float safeDim = (std::isfinite(sceneMaxDim) && sceneMaxDim > 0.05f) ? sceneMaxDim : 1.0f;
    const float aspect = dispW / dispH;
    const glm::mat4 view = glm::lookAt(camPos, camPos + camFront, camUp);
    const glm::mat4 proj = glm::perspective(glm::radians(safeFov), aspect, 0.05f, safeDim * 50.0f);
    const glm::vec4 clip = proj * view * glm::vec4(worldPos, 1.0f);
    if (clip.w <= 1e-5f) return false;
    const glm::vec3 ndc = glm::vec3(clip) / clip.w;
    if (ndc.z < -1.0f || ndc.z > 1.0f) return false;
    outX = (ndc.x * 0.5f + 0.5f) * dispW;
    outY = (0.5f - ndc.y * 0.5f) * dispH;
    return std::isfinite(outX) && std::isfinite(outY);
}

inline bool aeroRaycastSlicePlane(const glm::vec3& origin, const glm::vec3& dir,
                                  int axis, float pos01,
                                  float& outT, glm::vec3& outPoint, glm::vec3& outNormal) {
    if (axis < 0 || axis > 2) return false;
    glm::vec3 sliceOrig(0.0f);
    int uAxis = 0, vAxis = 1;
    float uMin = 0.0f, uMax = 0.0f, vMin = 0.0f, vMax = 0.0f;
    computeSliceBounds(axis, pos01, sliceOrig, uAxis, vAxis, uMin, uMax, vMin, vMax);
    const float denom = dir[axis];
    if (std::fabs(denom) < 1e-6f) return false;
    const float t = (sliceOrig[axis] - origin[axis]) / denom;
    if (!(t > 1e-4f)) return false;
    const glm::vec3 p = origin + dir * t;
    if (p[uAxis] < uMin || p[uAxis] > uMax || p[vAxis] < vMin || p[vAxis] > vMax) return false;
    outT = t;
    outPoint = p;
    outNormal = glm::vec3(0.0f);
    outNormal[axis] = (denom < 0.0f) ? 1.0f : -1.0f;
    return true;
}

inline AeroProbeSample aeroSampleFlowAtPoint(const glm::vec3& worldPos,
                                             const glm::vec3& surfNormal,
                                             bool isModelSurface,
                                             int triIndex) {
    AeroProbeSample s;
    s.valid = true;
    s.hitModel = isModelSurface;
    s.hitSlice = !isModelSurface;
    s.triIndex = triIndex;
    s.worldPos = worldPos;
    s.normal = surfNormal;

    // Для точки прямо на поверхности твёрдого тела отступаем на пол-ячейки вдоль нормали,
    // чтобы не попасть в маску bounce-back с нулевой скоростью прилипания.
    glm::vec3 samplePos = worldPos;
    if (isModelSurface) {
        float off = 0.02f * ((maxDim > 1e-3f) ? maxDim : 1.0f);
        if (lbmInitialized && lbmNx > 1 && lbmNy > 1 && lbmNz > 1) {
            const float dx = (lbmCellSizeX > 1e-5f) ? lbmCellSizeX : ((lbmMaxX - lbmMinX) / (float)(lbmNx - 1));
            if (std::isfinite(dx) && dx > 1e-5f) off = 0.6f * dx;
        }
        samplePos = worldPos + surfNormal * off;
    }

    s.velocity = computeVelocityFieldCPU(samplePos, flowParams);
    s.speed = glm::length(s.velocity);
    const float sos = (speedOfSound > 1.0f) ? speedOfSound : 340.3f;
    s.mach = s.speed / sos;

    const float rhoInf = (airDensity > 1e-4f) ? airDensity : 1.225f;
    const float vInf = std::max(std::fabs(flowSpeed), 0.1f);
    const float qInf = 0.5f * rhoInf * vInf * vInf;

    float pPa = 0.0f;
    if (lbmInitialized && getLBMPressureWorldChecked(samplePos, &pPa)) {
        s.pressurePa = pPa;
        s.cp = (qInf > 1e-5f) ? (pPa / qInf) : 0.0f;
        s.vorticity = getLBMVorticityWorld(samplePos);
        s.qCriterion = getLBMQWorld(samplePos);
        s.tke = getLBMTKEWorld(samplePos);
    } else {
        const float ratio = s.speed / vInf;
        s.cp = 1.0f - ratio * ratio;
        s.pressurePa = s.cp * qInf;
    }

    const float tInf = (airTemperature > 50.0f && std::isfinite(airTemperature)) ? airTemperature : 288.15f;
    // Изоэнтропическая оценка температуры торможения при сжимаемости + учёт LBM Cp
    const float gamma = 1.4f;
    s.temperatureK = tInf * (1.0f + 0.5f * (gamma - 1.0f) * s.mach * s.mach * std::max(0.0f, s.cp));
    return s;
}

inline AeroProbeSample aeroProbeAlongRay(AeroSurfacePicker& picker,
                                         const std::vector<float>& vertices,
                                         uint64_t meshRevision,
                                         const glm::vec3& rayOrig,
                                         const glm::vec3& rayDir,
                                         bool checkSlice,
                                         int sliceAxis,
                                         float slicePos01) {
    picker.ensureBuilt(vertices, meshRevision);

    float tModel = 1e30f;
    glm::vec3 pModel(0.0f), nModel(0.0f, 1.0f, 0.0f);
    int triIdx = -1;
    const bool hitM = picker.raycastModel(rayOrig, rayDir, tModel, pModel, nModel, &triIdx);

    float tSlice = 1e30f;
    glm::vec3 pSlice(0.0f), nSlice(0.0f, 1.0f, 0.0f);
    const bool hitS = checkSlice && aeroRaycastSlicePlane(rayOrig, rayDir, sliceAxis, slicePos01,
                                                          tSlice, pSlice, nSlice);

    if (hitM && (!hitS || tModel <= tSlice)) {
        // Ориентируем нормаль навстречу лучу для однозначного отступа в поток
        if (glm::dot(nModel, rayDir) > 0.0f) nModel = -nModel;
        return aeroSampleFlowAtPoint(pModel, nModel, true, triIdx);
    }
    if (hitS) {
        return aeroSampleFlowAtPoint(pSlice, nSlice, false, -1);
    }
    return AeroProbeSample{};
}

inline AeroProbeToolState& aeroProbeState() {
    static AeroProbeToolState s;
    return s;
}

inline AeroMeasureState& aeroMeasureState() {
    static AeroMeasureState s;
    return s;
}

inline AeroSurfacePicker& aeroSurfacePicker() {
    static AeroSurfacePicker s;
    return s;
}

#endif // AEROS_PROBE_H
