#include <glad/glad.h>
#include <glm/glm.hpp>

#include <cmath>
#include <vector>
#include <iostream>
#include <chrono>
#include <algorithm>

#include "version.h"   // v1.36.0 — версия в журнале из одного места
#include "globals.h"
#include "render_mode.h"
#include "flow_field.h"
#include "voxel_grid.h"
#include "streamlines.h"
#include "lbm.h"
#include "forces.h"

#ifdef _OPENMP
#include <omp.h>
#endif

// =====================================================
// Линии тока — v1.19.0 Physics Logic Fix — аэродинамика
// - RK45 адаптивный с контролем ошибки
// - Сидинг по аэродинамике: LE + вихревые зоны
// - Терминация: стагнация, вихрь, выход, поверхность, отрыв
// - Использует данные: Re, Mach, Cp, vorticity
// =====================================================

inline glm::vec3 safeVelocity(const glm::vec3& pos, const FlowParams& prm) {
    if (!std::isfinite(pos.x)) return glm::vec3(0);
    if (!g_distanceField.empty()) {
        float d = sampleSDFCPU(pos);
        if (d <= 0.0f) return glm::vec3(0.0f);
    }
    glm::vec3 v = computeVelocityFieldCPU(pos, prm);
    if (!std::isfinite(v.x)) return glm::vec3(0);
    float mag2 = glm::dot(v,v);
    float maxV = prm.maxSpeed * 2.2f;
    if (mag2 > maxV*maxV) v *= maxV / sqrtf(mag2);
    return v;
}

// RK4 с физичной скоростью.
//
// v1.34.0 — убраны досрочные выходы из середины стадии. Раньше, если на
// промежуточной стадии скорость оказывалась почти нулевой (рядом с точкой
// торможения), функция возвращала p + k1 или p + k2 — то есть не результат
// RK4, а один из промежуточных векторов. У поверхности это давало
// систематический сдвиг линий тока в сторону потока. Теперь при вырожденной
// стадии берётся скорость предыдущей стадии (предел непрерывности), и
// комбинация RK4 остаётся корректной.
inline glm::vec3 rk4StepPhys(const glm::vec3& p, float dt, const FlowParams& prm) {
    if (!std::isfinite(p.x) || dt < 1e-8f) return p;
    glm::vec3 v1 = safeVelocity(p, prm);
    if (glm::length(v1) < 1e-8f) return p;
    glm::vec3 k1 = v1 * dt;
    glm::vec3 v2 = safeVelocity(p + k1 * 0.5f, prm);
    if (glm::length(v2) < 1e-8f) v2 = v1;
    glm::vec3 k2 = v2 * dt;
    glm::vec3 v3 = safeVelocity(p + k2 * 0.5f, prm);
    if (glm::length(v3) < 1e-8f) v3 = v2;
    glm::vec3 k3 = v3 * dt;
    glm::vec3 v4 = safeVelocity(p + k3, prm);
    if (glm::length(v4) < 1e-8f) v4 = v3;
    glm::vec3 k4 = v4 * dt;
    glm::vec3 res = p + (k1 + 2.0f*k2 + 2.0f*k3 + k4) * (1.0f/6.0f);
    if (!std::isfinite(res.x)) return p + k1;
    return res;
}

// RK45 (Dormand–Prince 5(4)) с настоящей вложенной оценкой ошибки.
//
// v1.34.0 — раньше здесь стояла «оценка ошибки» из пяти слагаемых с
// коэффициентами 0.1/0.2/0.3/0.2/0.2, не являющаяся ни одним известным
// методом: сравнивались две произвольные комбинации, и полученное число не
// было ошибкой шага. Адаптивный шаг подбирался по этому числу, то есть
// управлялся шумом. Теперь используется стандартная пара Dormand–Prince:
// пятого порядка решение y5 и вложенное четвёртого порядка y4, разность
// которых и есть оценка локальной ошибки. Коэффициенты — классические
// (Dormand & Prince, 1980), их можно сверить с любой книгой по ЧМ.
inline std::pair<glm::vec3,float> rk45Step(const glm::vec3& p, float dt, const FlowParams& prm) {
    glm::vec3 k1 = safeVelocity(p, prm);
    if (glm::length(k1) < 1e-8f) return {p, 0.0f};
    k1 *= dt;

    glm::vec3 k2 = safeVelocity(p + k1 * (1.0f/5.0f), prm) * dt;
    glm::vec3 k3 = safeVelocity(p + (k1*(3.0f/40.0f) + k2*(9.0f/40.0f)), prm) * dt;
    glm::vec3 k4 = safeVelocity(p + (k1*(44.0f/45.0f) - k2*(56.0f/15.0f) + k3*(32.0f/9.0f)), prm) * dt;
    glm::vec3 k5 = safeVelocity(p + (k1*(19372.0f/6561.0f) - k2*(25360.0f/2187.0f)
                                     + k3*(64448.0f/6561.0f) - k4*(212.0f/729.0f)), prm) * dt;
    glm::vec3 k6 = safeVelocity(p + (k1*(9017.0f/3168.0f) - k2*(355.0f/33.0f)
                                     + k3*(46732.0f/5247.0f) + k4*(49.0f/176.0f)
                                     - k5*(5103.0f/18656.0f)), prm) * dt;

    glm::vec3 y5 = p + k1*(35.0f/384.0f) + k3*(500.0f/1113.0f) + k4*(125.0f/192.0f)
                     - k5*(2187.0f/6784.0f) + k6*(11.0f/84.0f);

    glm::vec3 k7 = safeVelocity(y5, prm) * dt;
    glm::vec3 y4 = p + k1*(5179.0f/57600.0f) + k3*(7571.0f/16695.0f) + k4*(393.0f/640.0f)
                     - k5*(92097.0f/339200.0f) + k6*(187.0f/2100.0f) + k7*(1.0f/40.0f);

    float err = glm::length(y5 - y4);
    if (!std::isfinite(err)) err = 1e9f;
    if (!std::isfinite(y5.x)) y5 = p;
    return {y5, err};
}

void computeStreamlines() {
    updateFlowParams();
    if (maxDim < 0.001f || !std::isfinite(maxDim)) return;

    auto t0 = std::chrono::high_resolution_clock::now();

    glm::vec3 flowDir(flowParams.vx, flowParams.vy, flowParams.vz);
    float flowLen = glm::length(flowDir);
    if (flowLen < 1e-6f || !std::isfinite(flowLen)) flowDir = glm::vec3(1,0,0);
    else flowDir /= flowLen;

    glm::vec3 upRef(0.0f, 1.0f, 0.0f);
    if (fabs(glm::dot(upRef, flowDir)) > 0.95f) upRef = glm::vec3(1.0f, 0.0f, 0.0f);
    glm::vec3 right = glm::cross(flowDir, upRef);
    float rl = glm::length(right);
    if (rl < 1e-6f || !std::isfinite(rl)) right = glm::vec3(0,0,1);
    else right = glm::normalize(right);
    glm::vec3 up = glm::cross(right, flowDir);
    float ul = glm::length(up);
    if (ul < 1e-6f || !std::isfinite(ul)) up = glm::vec3(0,1,0);
    else up = glm::normalize(up);

    // Аэродинамический сидинг: передняя кромка + зоны отрыва
    const bool useLBMDom = (lbmParams.enabled && lbmInitialized &&
                            lbmMaxX > lbmMinX && lbmMaxY > lbmMinY && lbmMaxZ > lbmMinZ);
    const float lbmPadCell = useLBMDom
        ? 1.5f * std::max({lbmCellSizeX, lbmCellSizeY, lbmCellSizeZ, 1e-6f}) : 0.0f;
    const glm::vec3 domMin(lbmMinX + lbmPadCell, lbmMinY + lbmPadCell, lbmMinZ + lbmPadCell);
    const glm::vec3 domMax(lbmMaxX - lbmPadCell, lbmMaxY - lbmPadCell, lbmMaxZ - lbmPadCell);

    auto projectIntoLBMDomain = [&](glm::vec3& pt) -> bool {
        if (!useLBMDom) return true;
        if (domMin.x >= domMax.x || domMin.y >= domMax.y || domMin.z >= domMax.z) return false;
        if (pt.x >= domMin.x && pt.x <= domMax.x &&
            pt.y >= domMin.y && pt.y <= domMax.y &&
            pt.z >= domMin.z && pt.z <= domMax.z) {
            return true;
        }
        float tMin = -1e30f, tMax = 1e30f;
        for (int ax = 0; ax < 3; ++ax) {
            float d = flowDir[ax];
            if (std::fabs(d) < 1e-6f) {
                if (pt[ax] < domMin[ax] || pt[ax] > domMax[ax]) return false;
            } else {
                float t1 = (domMin[ax] - pt[ax]) / d;
                float t2 = (domMax[ax] - pt[ax]) / d;
                if (t1 > t2) std::swap(t1, t2);
                tMin = std::max(tMin, t1);
                tMax = std::min(tMax, t2);
                if (tMin > tMax) return false;
            }
        }
        if (tMax <= 0.0f) return false;
        float tEnter = std::max(0.0f, tMin);
        float tMid = std::min(tMax, tEnter + 0.05f * (tMax - tEnter));
        pt += flowDir * tMid;
        return (pt.x >= lbmMinX && pt.x <= lbmMaxX &&
                pt.y >= lbmMinY && pt.y <= lbmMaxY &&
                pt.z >= lbmMinZ && pt.z <= lbmMaxZ);
    };

    float startDist = maxDim * 1.1f;
    if (!std::isfinite(startDist)) startDist = 1.0f;
    glm::vec3 startPlaneCenter = center - flowDir * startDist;
    startPlaneCenter.x = glm::clamp(startPlaneCenter.x, flowParams.minX + 0.1f*maxDim, flowParams.maxX - 0.1f*maxDim);
    startPlaneCenter.y = glm::clamp(startPlaneCenter.y, flowParams.minY + 0.1f*maxDim, flowParams.maxY - 0.1f*maxDim);
    startPlaneCenter.z = glm::clamp(startPlaneCenter.z, flowParams.minZ + 0.1f*maxDim, flowParams.maxZ - 0.1f*maxDim);
    if (!std::isfinite(startPlaneCenter.x)) startPlaneCenter = center - flowDir*maxDim;

    float spread = maxDim * 0.90f;
    if (useLBMDom) {
        const float domSpan = std::min({lbmMaxX - lbmMinX, lbmMaxY - lbmMinY, lbmMaxZ - lbmMinZ});
        spread = std::min(spread, 0.45f * domSpan);
    }
    if (!std::isfinite(spread) || spread < 1e-6f) spread = 1.0f;

    std::vector<glm::vec3> startPoints;
    startPoints.reserve(numStreamlines);

    // 1) Если включён CFD-срез, размещаем 25% линий тока в плоскости среза перед телом,
    //    чтобы сразу была видна плотная картина обтекания в выбранном сечении.
    if (showSlicePlane && aeroShowSlice && numStreamlines >= 8) {
        glm::vec3 pSlice(0.0f);
        int uAx = 0, vAx = 2;
        float uMn = -1.0f, uMx = 1.0f, vMn = -1.0f, vMx = 1.0f;
        computeSliceBounds(aeroSliceAxis, aeroSlicePos, pSlice, uAx, vAx, uMn, uMx, vMn, vMx);
        const float sliceCoord = pSlice[aeroSliceAxis];

        glm::vec3 inPlaneTang = flowDir;
        inPlaneTang[aeroSliceAxis] = 0.0f;
        if (glm::length(inPlaneTang) > 1e-4f) {
            inPlaneTang = glm::normalize(inPlaneTang);
            glm::vec3 inPlaneOrtho(0.0f);
            inPlaneOrtho[uAx] = -inPlaneTang[vAx];
            inPlaneOrtho[vAx] =  inPlaneTang[uAx];
            if (glm::length(inPlaneOrtho) > 1e-4f) inPlaneOrtho = glm::normalize(inPlaneOrtho);

            const int rakeCount = std::max(4, std::min(numStreamlines / 4, 80));
            for (int ri = 0; ri < rakeCount; ++ri) {
                const float frac = (rakeCount <= 1) ? 0.0f : ((float)ri / (float)(rakeCount - 1) - 0.5f) * 2.0f;
                const float fConc = frac * (0.40f + 0.60f * frac * frac);
                glm::vec3 sp = center - inPlaneTang * (maxDim * 0.95f) + inPlaneOrtho * (fConc * spread);
                sp[aeroSliceAxis] = sliceCoord;
                if (!std::isfinite(sp.x)) continue;
                if (!projectIntoLBMDomain(sp)) continue;
                if (!g_distanceField.empty() && sampleSDFCPU(sp) <= 0.0f) continue;
                startPoints.push_back(sp);
            }
        }
    }

    // 2) Основная 2D-решётка со сгущением к центру (кубическая концентрация к оси тела).
    const int remGridTarget = std::max(1, numStreamlines - (int)startPoints.size());
    int grid = (int)ceilf(sqrtf((float)remGridTarget * 1.25f));
    if (grid < 1) grid = 1;
    if (grid > 44) grid = 44;

    for (int gy = 0; gy < grid && (int)startPoints.size() < numStreamlines; gy++) {
        for (int gx = 0; gx < grid && (int)startPoints.size() < numStreamlines; gx++) {
            float fx = (grid <= 1) ? 0.0f : ((float)gx/(grid-1) - 0.5f) * 2.0f;
            float fy = (grid <= 1) ? 0.0f : ((float)gy/(grid-1) - 0.5f) * 2.0f;
            // Сгущение к оси тела (кубическое смешивание: 35% линейного + 65% кубического)
            fx = fx * (0.35f + 0.65f * fx * fx);
            fy = fy * (0.35f + 0.65f * fy * fy);
            glm::vec3 sp = startPlaneCenter + right*(fx*spread) + up*(fy*spread);
            if (!std::isfinite(sp.x)) continue;
            if (!projectIntoLBMDomain(sp)) continue;
            if (!g_distanceField.empty() && sampleSDFCPU(sp) <= 0.0f) continue;
            startPoints.push_back(sp);
        }
    }

    // 3) Если нужно больше — добавляем концентрические кольца вокруг передней кромки.
    if ((int)startPoints.size() < numStreamlines) {
        glm::vec3 LE = center - flowDir * (maxDim * 0.55f);
        int need = numStreamlines - (int)startPoints.size();
        int rings = (int)sqrtf((float)need) + 1;
        for (int r=0; r<rings && (int)startPoints.size() < numStreamlines; r++) {
            float radius = (float)(r+1)/rings * maxDim*0.48f;
            int pts = 8 + r*4;
            for (int a=0; a<pts && (int)startPoints.size() < numStreamlines; a++) {
                float ang = (float)a/pts * 6.2831853f;
                glm::vec3 offset = right * (cosf(ang)*radius) + up * (sinf(ang)*radius);
                glm::vec3 sp = LE + offset - flowDir * maxDim*0.25f;
                if (!std::isfinite(sp.x)) continue;
                if (!projectIntoLBMDomain(sp)) continue;
                if (!g_distanceField.empty() && sampleSDFCPU(sp) <= 0.0f) continue;
                startPoints.push_back(sp);
            }
        }
    }

    if ((int)startPoints.size() > numStreamlines) startPoints.resize(numStreamlines);
    int numLines = (int)startPoints.size();
    if (numLines == 0) return;
    std::vector<std::vector<float>> localVerts(numLines);
    float spdMin = 0.0f, spdMax = flowSpeed * 1.65f;
    aeroEffectiveSpeedRange(spdMin, spdMax);
    const float spdSpan = std::max(0.05f, spdMax - spdMin);
    float groundY = g_voxMinY + aeroGroundHeight;

    #ifdef _OPENMP
    #pragma omp parallel for schedule(dynamic)
    #endif
    for (int li = 0; li < numLines; ++li) {
        glm::vec3 start = startPoints[li];
        std::vector<float> verts;
        verts.reserve(streamlineSteps * 12);

        glm::vec3 p = start, prev = p;
        if (!std::isfinite(p.x)) continue;
        glm::vec3 v_prev = safeVelocity(prev, flowParams);
        if (!std::isfinite(v_prev.x)) v_prev = flowDir * flowSpeed;
        float speedPrev = glm::length(v_prev);
        if (!std::isfinite(speedPrev)) speedPrev = flowSpeed;
        glm::vec3 c_prev;
        if (aeroColorStreamlinesByVelocity) {
            c_prev = getVelocityMagnitudeColor(std::max(0.0f, speedPrev - spdMin), spdSpan);
        } else {
            float d_prev = sampleSDFCPU(prev);
            c_prev = colorForPoint(v_prev, d_prev, flowParams);
        }
        if (!std::isfinite(c_prev.x)) c_prev = glm::vec3(0.3f,0.8f,1.0f);

        const float vRef = std::max(flowSpeed, 1e-3f);
        const float tChar = maxDim / vRef;
        float baseCfg = streamlineStepSize;
        if (!std::isfinite(baseCfg) || baseCfg < 1e-6f) baseCfg = 0.08f;
        float dt = baseCfg * tChar;

        int stagnationCounter = 0;
        int bounceCount = 0;
        int reversalCount = 0;
        bool hasPrevSeg = false;
        glm::vec3 prevSegDir(0.0f);
        for (int s = 0; s < streamlineSteps; s++) {
            glm::vec3 v = safeVelocity(p, flowParams);
            if (!std::isfinite(v.x)) break;
            float speed = glm::length(v);
            if (speed < 1e-4f * vRef) {
                stagnationCounter++;
                if (stagnationCounter > 5) break; // застой
            } else stagnationCounter = 0;
            if (!std::isfinite(speed)) break;

            // Адаптивный шаг по физике (нормирован на maxDim): уменьшаем вблизи тела и в вихрях
            float baseStep = baseCfg * maxDim;
            float distToCenter = glm::length(p - center);
            if (distToCenter < maxDim*1.2f) baseStep *= 0.35f;
            if (distToCenter < maxDim*0.6f) baseStep *= 0.45f;
            if (lbmParams.enabled && lbmInitialized) {
                float vortNorm = getLBMVorticityWorld(p) * tChar;
                if (vortNorm > 0.5f) baseStep *= 0.5f; // в вихре мельче
                if (vortNorm > 2.0f) baseStep *= 0.5f;
            }
            // По кривизне: нормированное ускорение a * maxDim / V^2
            float accel = glm::length(v - v_prev) / (dt + 1e-9f);
            if (accel * tChar / vRef > 1.5f) baseStep *= 0.6f;

            float curDt = baseStep / (speed + 0.15f * vRef);
            const float minDt = 1e-4f * tChar;
            const float maxDt = 0.25f * tChar;
            if (curDt > maxDt) curDt = maxDt;
            if (curDt < minDt) curDt = minDt;

            // RK45 с контролем ошибки (допуск пропорционален шагу и maxDim)
            auto [pNext, err] = rk45Step(p, curDt, flowParams);
            {
                float stepLen = glm::length(pNext - p);
                float tol = std::max(1e-5f * maxDim, 0.02f * stepLen);
                int adaptIter = 0;
                while (err > tol && adaptIter < 4) {
                    curDt *= 0.5f;
                    auto res = rk45Step(p, curDt, flowParams);
                    pNext = res.first;
                    err = res.second;
                    adaptIter++;
                }
            }
            dt = curDt;

            if (!std::isfinite(pNext.x)) break;

            // Коллизия с телом — плавное скольжение по поверхности без пилообразных отскоков
            bool hitBody = false;
            if (!g_distanceField.empty()) {
                float d = sampleSDFCPU(pNext);
                if (d <= 0.0f) {
                    hitBody = true;
                    glm::vec3 n = sdfNormalCPU(pNext);
                    float nl = glm::length(n);
                    if (nl > 1e-6f) {
                        n /= nl;
                        const float pushOut = std::max(flowParams.cellSizeX * 0.28f, 1e-4f * maxDim);
                        glm::vec3 tang = v - n * glm::dot(v, n);
                        float tLen = glm::length(tang);
                        if (tLen > 1e-5f * vRef) {
                            pNext = p + (tang / tLen) * std::min(glm::length(pNext - p), curDt * speed) + n * (std::fabs(d) + pushOut);
                        } else {
                            pNext += n * (std::fabs(d) + pushOut);
                        }
                        if (sampleSDFCPU(pNext) <= 0.0f) {
                            if (glm::dot(flowDir, n) > 0.25f) break; // отрыв на кормовой кромке
                            pNext += n * pushOut * 2.0f;
                            if (sampleSDFCPU(pNext) <= 0.0f) break;
                        }
                    } else break;
                }
            }
            if (hitBody) {
                bounceCount++;
                if (bounceCount >= 8) break;
            } else {
                bounceCount = 0;
            }

            if (aeroGroundEffect && pNext.y < groundY) {
                pNext.y = groundY + flowParams.cellSizeY*0.6f;
            }

            {
                float wakeExtend = useLBMDom ? maxDim * std::max(1.2f, aeroSliceSizeScale * 0.65f + aeroSliceExtendBehind) : maxDim * 2.8f;
                if (!std::isfinite(wakeExtend)) wakeExtend = 10.0f;
                if (pNext.x < flowParams.minX - wakeExtend || pNext.x > flowParams.maxX + wakeExtend ||
                    pNext.y < flowParams.minY - wakeExtend || pNext.y > flowParams.maxY + wakeExtend ||
                    pNext.z < flowParams.minZ - wakeExtend || pNext.z > flowParams.maxZ + wakeExtend)
                    break;
            }

            glm::vec3 segVec = pNext - prev;
            float segLen = glm::length(segVec);
            if (segLen > 1e-8f) {
                glm::vec3 segDir = segVec / segLen;
                if (hasPrevSeg && glm::dot(segDir, prevSegDir) < -0.35f) {
                    reversalCount++;
                    if (reversalCount >= 2) break;
                } else {
                    reversalCount = 0;
                }
                prevSegDir = segDir;
                hasPrevSeg = true;
            }

            // Терминация по вихрю: проверяем только на поздних шагах, чтобы не тратить
            // два лишних трилинейных поиска по сетке на каждом шаге.
            if (lbmParams.enabled && lbmInitialized && s > (int)(streamlineSteps * 0.7f)) {
                float vortNorm = getLBMVorticityWorld(pNext) * tChar;
                if (vortNorm > 3.0f && speed < flowSpeed*0.3f) {
                    float qCrit = getLBMQWorld(pNext);
                    if (qCrit > 0) break;
                }
            }

            glm::vec3 vNext = safeVelocity(pNext, flowParams);
            float speedNext = glm::length(vNext);
            if (!std::isfinite(speedNext)) speedNext = speed;

            glm::vec3 c_p;
            if (aeroColorStreamlinesByVelocity) {
                c_p = getVelocityMagnitudeColor(std::max(0.0f, speedNext - spdMin), spdSpan);
            } else {
                float d_p = sampleSDFCPU(pNext);
                c_p = colorForPoint(vNext, d_p, flowParams);
            }
            if (!std::isfinite(c_p.x)) c_p = glm::vec3(0.5f);

            verts.push_back(prev.x); verts.push_back(prev.y); verts.push_back(prev.z);
            verts.push_back(c_prev.x); verts.push_back(c_prev.y); verts.push_back(c_prev.z);
            verts.push_back(pNext.x); verts.push_back(pNext.y); verts.push_back(pNext.z);
            verts.push_back(c_p.x); verts.push_back(c_p.y); verts.push_back(c_p.z);

            prev = pNext; p = pNext; c_prev = c_p; v_prev = v;
        }
        localVerts[li] = std::move(verts);
    }

    size_t totalFloats = 0;
    for (auto& lv : localVerts) totalFloats += lv.size();
    std::vector<float> verts;
    verts.reserve(totalFloats);
    for (auto& lv : localVerts) verts.insert(verts.end(), lv.begin(), lv.end());

    auto t1 = std::chrono::high_resolution_clock::now();
    perfStreamlinesMs = std::chrono::duration<float, std::milli>(t1-t0).count();

    std::cout << "Streamlines " << AEROS_VERSION_STRING << " (RK45 aero" << (lbmParams.enabled ? "+LBM" : "") << (aeroColorStreamlinesByVelocity ? "+VelColor" : "") << "): " << numLines << " lines, " << (verts.size()/6) << " vertices in " << perfStreamlinesMs << " ms" << std::endl;
    streamlineVertexCount = (int)(verts.size() / 6);
    // v1.33.0 — копия для Vulkan-бэкенда (он рисует из памяти процесса, а не из VBO).
    streamlineCpuVerts = verts;

    // v1.33.0 — VBO линий тока нужен только OpenGL-ветке (Vulkan читает
    // streamlineCpuVerts).
    if (glBackendActive()) {
    if (streamlineVAO == 0) glGenVertexArrays(1, &streamlineVAO);
    if (streamlineVBO == 0) glGenBuffers(1, &streamlineVBO);
    glBindVertexArray(streamlineVAO);
    glBindBuffer(GL_ARRAY_BUFFER, streamlineVBO);
    glBufferData(GL_ARRAY_BUFFER, verts.size()*sizeof(float),
                 verts.empty()?nullptr:verts.data(), GL_DYNAMIC_DRAW);
    glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, 6*sizeof(float), (void*)0);
    glEnableVertexAttribArray(0);
    glVertexAttribPointer(1, 3, GL_FLOAT, GL_FALSE, 6*sizeof(float), (void*)(3*sizeof(float)));
    glEnableVertexAttribArray(1);
    glBindVertexArray(0);
    }
}
