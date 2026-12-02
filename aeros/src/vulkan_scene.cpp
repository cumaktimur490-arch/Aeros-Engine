// =====================================================
// v1.33.0 — сборка сцены для Vulkan-бэкенда (см. vulkan_scene.h).
//
// Важно: здесь нет ни одного вызова OpenGL. Всё, что нужно, уже лежит в
// общих массивах движка (g_vertices/g_normals/g_vertexColors, particlePositions,
// streamlineCpuVerts) — те же данные, что загружаются в VBO для OpenGL.
// =====================================================

#include "vulkan_scene.h"

#include "globals.h"
#include "flow_field.h"
#include "flow_params.h"
#include "forces.h"
#include "lbm.h"
#include "interesting.h"
#include "scene_geometry.h"
#include "vulkan_renderer.h"
#include "camera_benchmark.h"
#include "phys_sim.h"

#include <glm/gtc/matrix_transform.hpp>

#include <cmath>
#include <vector>

namespace {

// Сколько делений у сетки на земле: в OpenGL-ветке рисуется 82 линии
// (glDrawArrays(GL_LINES, 0, 82*2)), то есть 41 деление в каждую сторону.
constexpr int kGridDivisions = 41;

glm::vec3 safeColor(glm::vec3 c, glm::vec3 fallback) {
    if (!std::isfinite(c.x) || !std::isfinite(c.y) || !std::isfinite(c.z)) return fallback;
    return glm::clamp(c, glm::vec3(0.0f), glm::vec3(1.0f));
}

}  // namespace

void buildVulkanScene(IRenderer* renderer, const VulkanSceneFrame& frame) {
    if (!renderer || !renderer->isVulkanBackend()) return;

    const glm::mat4 viewProj = frame.projection * frame.view;
    const glm::vec3 lightDir = frame.lightPos - frame.cameraPos;  // направление «к свету»
    renderer->beginScene(viewProj, frame.model, frame.cameraPos, lightDir, lightingEnabled);

    // ---------- земля и сетка ----------
    if (showGroundPlane || aeroGroundEffect) {
        float groundY = frame.groundY;
        if (!std::isfinite(groundY)) groundY = minBB.y - frame.maxDim * 0.1f;
        // В OpenGL-ветке земля — квадрат -1..1, растянутый на maxDim*2.5,
        // значит полуразмер равен maxDim*2.5.
        const float half = std::max(frame.maxDim * 2.5f, 1e-3f);
        const float groundA = std::isfinite(groundAlpha) ? glm::clamp(groundAlpha, 0.0f, 1.0f) : 1.0f;
        renderer->sceneGroundPlane(center, half, groundY, safeColor(groundColor, glm::vec3(0.25f)),
                                   groundA);
        renderer->sceneGrid(center, half, groundY, kGridDivisions, glm::vec3(0.3f, 0.3f, 0.35f), 0.18f);
    }

    // ---------- модель ----------
    if (showModel && frame.modelVisibleInFrustum && modelVertexCount > 0) {
        const size_t needed = (size_t)modelVertexCount * 3;
        if (g_vertices.size() >= needed && g_normals.size() >= needed) {
            // Цвета вершин (карта давления или поле МКЭ) используются только когда
            // они действительно есть и включён соответствующий режим — иначе
            // множитель цвета, как в OpenGL-ветке при useVertexColor = 0.
            const bool wantVertexColors = (showPressure || caeColorOverride) &&
                                          g_vertexColors.size() >= needed;
            const float* colors = wantVertexColors ? g_vertexColors.data() : nullptr;
            const glm::vec3 tint = wantVertexColors ? glm::vec3(1.0f)
                                                    : safeColor(modelColor, glm::vec3(0.7f));
            renderer->sceneModel(g_vertices.data(), g_normals.data(), colors, modelVertexCount, tint);
        }
    }

    // ---------- препятствие (эллипсоид) ----------
    if (showObstacle) {
        const glm::vec3 radii(std::isfinite(flowParams.radiusX) ? flowParams.radiusX : 1.0f,
                              std::isfinite(flowParams.radiusY) ? flowParams.radiusY : 1.0f,
                              std::isfinite(flowParams.radiusZ) ? flowParams.radiusZ : 1.0f);
        // Геометрия не меняется, пока не изменятся радиусы: считаем один раз.
        static std::vector<float> cached;
        static glm::vec3 cachedRadii(0.0f);
        if (cached.empty() || cachedRadii != radii) {
            cached = scenegem::ellipsoidTriangles(radii, 24, 32);
            cachedRadii = radii;
        }
        if (!cached.empty()) {
            // Позиции уже умножены на радиусы, поэтому матрица — только перенос.
            const glm::mat4 placement = glm::translate(glm::mat4(1.0f), center);
            renderer->sceneTriangles(cached.data(), cached.data() + 3, nullptr,
                                     (int)(cached.size() / 6), placement,
                                     safeColor(obstacleColor, glm::vec3(0.4f, 0.6f, 1.0f)),
                                     std::isfinite(obstacleAlpha) ? glm::clamp(obstacleAlpha, 0.0f, 1.0f) : 1.0f);
        }
    }

    // ---------- линии тока ----------
    if (showStreamlines && streamlineVertexCount > 0 &&
        streamlineCpuVerts.size() >= (size_t)streamlineVertexCount * 6) {
        renderer->sceneLines(streamlineCpuVerts.data(), streamlineVertexCount, glm::vec3(1.0f),
                             std::isfinite(streamlineAlpha) ? glm::clamp(streamlineAlpha, 0.0f, 1.0f) : 1.0f,
                             std::isfinite(streamlineWidth) ? streamlineWidth : 1.0f, frame.model);
    }

    // ---------- габарит, оси, срез, стрелки ----------
    if (showBoundingBox) {
        // Кэш пересобирается при смене габарита: после загрузки другой модели
        // старый параллелепипед показывать нельзя.
        static std::vector<float> cachedLines;
        static glm::vec3 cachedMin(0.0f), cachedMax(0.0f);
        static glm::vec3 cachedColor(0.0f);
        const glm::vec3 boxColor = safeColor(bboxColor, glm::vec3(1.0f));
        if (cachedLines.empty() || cachedMin != minBB || cachedMax != maxBB || cachedColor != boxColor) {
            cachedLines = scenegem::boundingBoxLines(minBB, maxBB, boxColor);
            cachedMin = minBB;
            cachedMax = maxBB;
            cachedColor = boxColor;
        }
        if (!cachedLines.empty())
            renderer->sceneLines(cachedLines.data(), (int)(cachedLines.size() / 6), glm::vec3(1.0f),
                                 1.0f, 1.0f, frame.model);
    }
    if (showAxes) {
        // Длина осей в OpenGL-ветке — maxDim * 0.6 (createAxesVAO при загрузке модели).
        static std::vector<float> cachedAxes;
        static float cachedAxisSize = 0.0f;
        const float axisSize = frame.maxDim * 0.6f;
        if (cachedAxes.empty() || cachedAxisSize != axisSize) {
            cachedAxes = scenegem::axisLines(axisSize, glm::vec3(1.0f, 0.0f, 0.0f),
                                             glm::vec3(0.0f, 1.0f, 0.0f), glm::vec3(0.0f, 0.0f, 1.0f));
            cachedAxisSize = axisSize;
        }
        renderer->sceneLines(cachedAxes.data(), (int)(cachedAxes.size() / 6), glm::vec3(1.0f),
                             1.0f, 1.0f, frame.model);
    }
    if (showSlicePlane && aeroShowSlice) {
        struct VkSliceCacheKey {
            int axis = -1;
            float pos = -1.0f;
            float sizeScale = -1.0f;
            float extendBehind = -1.0f;
            float offU = 9999.0f;
            float offV = 9999.0f;
            int res = -1;
            bool autoRange = true;
            float vMin = -1.0f;
            float vMax = -1.0f;
            int visMode = -1;
            int colorMap = -1;
            int lbmStep = -1;
            bool lbmOn = false;
            bool lbmInit = false;
            float speed = -1.0f;
            float az = 9999.0f;
            float el = 9999.0f;
            int vertCount = -1;
            bool groundEn = false;
            float groundH = 9999.0f;
            float flowTime = -1.0f;
            uint64_t revision = 0;
        };
        static VkSliceCacheKey vksc;
        static std::vector<float> vkPos, vkNorm, vkCol;
        const bool benchFreezeFlow = cameraOrbitBench().active && cameraOrbitBench().freezeFlow;
        const bool inspectFrozen = (physSimStage() == PhysSimStage::InspectReady);
        const float curFlowTime = flowParams.time;
        const bool animDirty = (!lbmParams.enabled && !benchFreezeFlow && !inspectFrozen &&
                                wakeStrength > 0.001f && timeScale > 1e-4f &&
                                std::fabs(curFlowTime - vksc.flowTime) >= 0.08f);
        const bool dirty = (vksc.axis != aeroSliceAxis) ||
                           (std::fabs(vksc.pos - aeroSlicePos) > 1e-4f) ||
                           (std::fabs(vksc.sizeScale - aeroSliceSizeScale) > 1e-4f) ||
                           (std::fabs(vksc.extendBehind - aeroSliceExtendBehind) > 1e-4f) ||
                           (std::fabs(vksc.offU - aeroSliceOffsetU) > 1e-4f) ||
                           (std::fabs(vksc.offV - aeroSliceOffsetV) > 1e-4f) ||
                           (vksc.res != aeroSliceResolution) ||
                           (vksc.autoRange != aeroSliceAutoRange) ||
                           (std::fabs(vksc.vMin - aeroSliceVMin) > 1e-4f) ||
                           (std::fabs(vksc.vMax - aeroSliceVMax) > 1e-4f) ||
                           (vksc.visMode != (int)aeroVisMode) ||
                           (vksc.colorMap != aeroColorMap) ||
                           (vksc.lbmOn != lbmParams.enabled) ||
                           (vksc.lbmInit != lbmInitialized) ||
                           (lbmInitialized && vksc.lbmStep != lbmCurrentStep) ||
                           (std::fabs(vksc.speed - flowSpeed) > 1e-4f) ||
                           (std::fabs(vksc.az - flowAzimuth) > 1e-3f) ||
                           (std::fabs(vksc.el - flowElevation) > 1e-3f) ||
                           (vksc.vertCount != modelVertexCount) ||
                           (vksc.groundEn != aeroGroundEffect) ||
                           (std::fabs(vksc.groundH - aeroGroundHeight) > 1e-4f) ||
                           animDirty ||
                           vkPos.empty();
        if (dirty) {
            buildCFDSliceMesh(aeroSliceAxis, aeroSlicePos, aeroSliceResolution, vkPos, vkNorm, vkCol);
            vksc.axis = aeroSliceAxis;
            vksc.pos = aeroSlicePos;
            vksc.sizeScale = aeroSliceSizeScale;
            vksc.extendBehind = aeroSliceExtendBehind;
            vksc.offU = aeroSliceOffsetU;
            vksc.offV = aeroSliceOffsetV;
            vksc.res = aeroSliceResolution;
            vksc.autoRange = aeroSliceAutoRange;
            vksc.vMin = aeroSliceVMin;
            vksc.vMax = aeroSliceVMax;
            vksc.visMode = (int)aeroVisMode;
            vksc.colorMap = aeroColorMap;
            vksc.lbmOn = lbmParams.enabled;
            vksc.lbmInit = lbmInitialized;
            vksc.lbmStep = lbmInitialized ? lbmCurrentStep : -1;
            vksc.speed = flowSpeed;
            vksc.az = flowAzimuth;
            vksc.el = flowElevation;
            vksc.vertCount = modelVertexCount;
            vksc.groundEn = aeroGroundEffect;
            vksc.groundH = aeroGroundHeight;
            vksc.flowTime = flowParams.time;
            ++vksc.revision;
        }
        if (!vkPos.empty()) {
            renderer->sceneSetLighting(false);
            renderer->sceneCachedTriangles(vkPos.data(), vkNorm.data(), vkCol.data(),
                                           (int)(vkPos.size() / 3), frame.model, glm::vec3(1.0f),
                                           glm::clamp(aeroSliceAlpha, 0.1f, 1.0f), vksc.revision);
            renderer->sceneSetLighting(lightingEnabled);
        }
        if (aeroSliceShowOutline) {
            glm::vec3 sOrg(0.0f);
            int uAx = 0, vAx = 2;
            float uMn = -1.0f, uMx = 1.0f, vMn = -1.0f, vMx = 1.0f;
            computeSliceBounds(aeroSliceAxis, aeroSlicePos, sOrg, uAx, vAx, uMn, uMx, vMn, vMx);
            const std::vector<float> outline = scenegem::sliceOutlineLinesFromBounds(
                sOrg, uAx, vAx, uMn, uMx, vMn, vMx, glm::vec3(0.2f, 0.8f, 1.0f));
            renderer->sceneLines(outline.data(), (int)(outline.size() / 6), glm::vec3(1.0f), 0.45f, 2.0f,
                                 frame.model);
        }
    }
    if (showLiftDrag) {
        const std::vector<float> arrows = scenegem::liftDragLines(
            centerOfPressure, dragVector, dragMagnitude, liftVector, liftMagnitude, momentVector,
            momentMagnitude, frame.maxDim);
        if (!arrows.empty())
            renderer->sceneLines(arrows.data(), (int)(arrows.size() / 6), glm::vec3(1.0f), 1.0f, 3.0f,
                                 frame.model);
    }

    if (aeroVolumetricEnabled || aeroShowVortexTubes || aeroShowStreaklines || aeroShowAeroAcoustic) {
        static std::vector<float> vkSmokePos, vkSmokeCol, vkVortexVerts, vkStreakVerts, vkAcoustPos, vkAcoustCol;
        static float s_lastIntFlowTime = -1.0f;
        static int s_lastIntStep = -999;
        static int s_lastIntFlags = -1;
        static bool s_hasIntCache = false;
        const int intFlags = (aeroVolumetricEnabled ? 1 : 0) | (aeroShowVortexTubes ? 2 : 0) |
                             (aeroShowStreaklines ? 4 : 0) | (aeroShowAeroAcoustic ? 8 : 0);
        const int curStep = lbmInitialized ? lbmCurrentStep : -1;
        const bool benchFreeze = cameraOrbitBench().active && cameraOrbitBench().freezeFlow;
        if (!s_hasIntCache || s_lastIntFlags != intFlags || s_lastIntStep != curStep ||
            (!benchFreeze && std::fabs(flowParams.time - s_lastIntFlowTime) > 1e-4f)) {
            buildInterestingRenderBuffers(vkSmokePos, vkSmokeCol, vkVortexVerts, vkStreakVerts, vkAcoustPos, vkAcoustCol);
            s_lastIntFlowTime = flowParams.time;
            s_lastIntStep = curStep;
            s_lastIntFlags = intFlags;
            s_hasIntCache = true;
        }
        const glm::mat4 worldIdentity(1.0f);
        if (!vkVortexVerts.empty()) {
            renderer->sceneLines(vkVortexVerts.data(), (int)(vkVortexVerts.size() / 6), glm::vec3(1.0f),
                                 glm::clamp(aeroVortexTubeOpacity, 0.1f, 1.0f), 2.5f, worldIdentity);
        }
        if (!vkStreakVerts.empty()) {
            renderer->sceneLines(vkStreakVerts.data(), (int)(vkStreakVerts.size() / 6), glm::vec3(1.0f),
                                 glm::clamp(aeroStreakOpacity, 0.1f, 1.0f), 2.0f, worldIdentity);
        }
        if (!vkSmokePos.empty()) {
            renderer->sceneParticles(vkSmokePos.data(), vkSmokeCol.data(),
                                     (int)(vkSmokePos.size() / 3), 6.0f);
        }
        if (!vkAcoustPos.empty()) {
            renderer->sceneParticles(vkAcoustPos.data(), vkAcoustCol.data(),
                                     (int)(vkAcoustPos.size() / 3), 9.0f);
        }
    }

    renderer->flushScene();
}
