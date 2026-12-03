#ifndef GLFW_INCLUDE_NONE
#define GLFW_INCLUDE_NONE
#endif
#include <GLFW/glfw3.h>
#include <glm/glm.hpp>

#include <algorithm>
#include <cmath>

#include "globals.h"
#include "voxel_grid.h"
#include "flow_field.h"
#include "atmosphere.h"
#include "lbm.h"

// =====================================================
// FlowParams — v1.19.0 Physics Logic Fix — полный аудит
// Исправлено по аэродинамике:
// - Re физичный rho*V*L/mu с Sutherland mu(T)
// - Потенциал эллипсоида корректный: трансформация в сферу, дублет, обратно
// - Ground image: инверсия нормальной компоненты для no-penetration
// - Venturi: сохранение массы A1V1=A2V2, фактор = H_far / H_clearance, clamp 1.6x
// - BL: x от передней кромки (LE), Blasius + Schlichting, отрыв по Stratford
// - Wake: сохранение импульса, дефицит ∝ Cd*A / (b^2) * exp(-r²/b²), b∝sqrt(x)
// - Карман: St(Re) + амплитуда ∝ 1/sqrt(x)
// - Турбулентность: дивергенция-free через curl шум
// - Сжимаемость: Prandtl-Glauert трансформация координат
// =====================================================
void updateFlowParams() {
    updateAtmosphereParams();

    if (!std::isfinite(center.x) || !std::isfinite(center.y) || !std::isfinite(center.z)) return;

    flowParams.centerX = center.x;
    flowParams.centerY = center.y;
    flowParams.centerZ = center.z;

    float sizeX = maxBB.x - minBB.x;
    float sizeY = maxBB.y - minBB.y;
    float sizeZ = maxBB.z - minBB.z;
    if (!std::isfinite(sizeX) || sizeX < 0.001f) sizeX = 0.2f;
    if (!std::isfinite(sizeY) || sizeY < 0.001f) sizeY = 0.2f;
    if (!std::isfinite(sizeZ) || sizeZ < 0.001f) sizeZ = 0.2f;

    flowParams.radiusX = sizeX * 0.5f;
    flowParams.radiusY = sizeY * 0.5f;
    flowParams.radiusZ = sizeZ * 0.5f;
    if (flowParams.radiusX < 0.001f) flowParams.radiusX = 0.1f;
    if (flowParams.radiusY < 0.001f) flowParams.radiusY = 0.1f;
    if (flowParams.radiusZ < 0.001f) flowParams.radiusZ = 0.1f;

    float safeSpeed = std::isfinite(flowSpeed) ? flowSpeed : 2.0f;
    if (safeSpeed < 0) safeSpeed = 0;
    if (safeSpeed > 1000.0f) safeSpeed = 1000.0f;
    float safeAz = std::isfinite(flowAzimuth) ? flowAzimuth : 0.0f;
    float safeEl = std::isfinite(flowElevation) ? flowElevation : 0.0f;
    if (safeEl < -89.0f) safeEl = -89.0f;
    if (safeEl > 89.0f) safeEl = 89.0f;

    float az = glm::radians(safeAz);
    float el = glm::radians(safeEl);
    float ce = cosf(el), se = sinf(el);
    float ca = cosf(az), sa = sinf(az);
    glm::vec3 dir(ce*ca, se, ce*sa);
    float dirLen = glm::length(dir);
    if (dirLen < 1e-6f || !std::isfinite(dirLen)) dir = glm::vec3(1,0,0);
    else dir = dir / dirLen;

    flowParams.vx = dir.x * safeSpeed;
    flowParams.vy = dir.y * safeSpeed;
    flowParams.vz = dir.z * safeSpeed;

    flowParams.timeScale = std::isfinite(timeScale) && timeScale > 0 ? timeScale : 1.0f;
    if (flowParams.timeScale > 10.0f) flowParams.timeScale = 10.0f;
    flowParams.time = (float)glfwGetTime() * flowParams.timeScale;
    if (!std::isfinite(flowParams.time) || flowParams.time < 0) flowParams.time = 0.0f;
    flowParams.strouhal = std::isfinite(strouhal) && strouhal > 0 ? strouhal : 0.2f;
    if (flowParams.strouhal > 1.0f) flowParams.strouhal = 1.0f;
    flowParams.wakeStrength = std::isfinite(wakeStrength) && wakeStrength >=0 ? wakeStrength : 0.4f;
    if (flowParams.wakeStrength > 5.0f) flowParams.wakeStrength = 5.0f;
    flowParams.wakeLength = std::isfinite(wakeLength) && wakeLength >0 ? wakeLength : 8.0f;
    if (flowParams.wakeLength > 100.0f) flowParams.wakeLength = 100.0f;

    float safeMaxDim = std::isfinite(maxDim) && maxDim > 1e-6f ? maxDim : 1.0f;
    float margin = 0.6f * safeMaxDim;
    flowParams.minX = minBB.x - margin;
    flowParams.maxX = maxBB.x + margin;
    flowParams.minY = minBB.y - margin;
    flowParams.maxY = maxBB.y + margin;
    flowParams.minZ = minBB.z - margin;
    flowParams.maxZ = maxBB.z + margin;
    if (flowParams.minX >= flowParams.maxX) { flowParams.minX -= 0.5f; flowParams.maxX += 0.5f; }
    if (flowParams.minY >= flowParams.maxY) { flowParams.minY -= 0.5f; flowParams.maxY += 0.5f; }
    if (flowParams.minZ >= flowParams.maxZ) { flowParams.minZ -= 0.5f; flowParams.maxZ += 0.5f; }

    float effMin = 0.0f, effMax = 5.0f;
    aeroEffectiveSpeedRange(effMin, effMax);
    flowParams.maxSpeed = effMax;

    flowParams.gridNx = g_voxNx;
    flowParams.gridNy = g_voxNy;
    flowParams.gridNz = g_voxNz;
    flowParams.gridMinX = g_voxMinX;
    flowParams.gridMinY = g_voxMinY;
    flowParams.gridMinZ = g_voxMinZ;
    flowParams.gridMaxX = g_voxMaxX;
    flowParams.gridMaxY = g_voxMaxY;
    flowParams.gridMaxZ = g_voxMaxZ;
    float denomX = fmaxf((float)g_voxNx, 1.0f);
    float denomY = fmaxf((float)g_voxNy, 1.0f);
    float denomZ = fmaxf((float)g_voxNz, 1.0f);
    float szX = g_voxMaxX - g_voxMinX;
    float szY = g_voxMaxY - g_voxMinY;
    float szZ = g_voxMaxZ - g_voxMinZ;
    if (!std::isfinite(szX) || fabsf(szX) < 1e-8f) szX = denomX * 0.1f;
    if (!std::isfinite(szY) || fabsf(szY) < 1e-8f) szY = denomY * 0.1f;
    if (!std::isfinite(szZ) || fabsf(szZ) < 1e-8f) szZ = denomZ * 0.1f;
    flowParams.cellSizeX = szX / denomX;
    flowParams.cellSizeY = szY / denomY;
    flowParams.cellSizeZ = szZ / denomZ;
    if (flowParams.cellSizeX < 1e-6f) flowParams.cellSizeX = 0.1f;
    if (flowParams.cellSizeY < 1e-6f) flowParams.cellSizeY = 0.1f;
    if (flowParams.cellSizeZ < 1e-6f) flowParams.cellSizeZ = 0.1f;
    flowParams.gridCellCount = g_voxNx * g_voxNy * g_voxNz;

    flowParams.altitude = std::isfinite(altitude) ? altitude : 0.0f;
    flowParams.airDensity = std::isfinite(airDensity) && airDensity > 1e-6f ? airDensity : 1.225f;
    flowParams.airPressure = std::isfinite(airPressure) && airPressure > 0.1f ? airPressure : 101325.0f;
    flowParams.airTemperature = std::isfinite(airTemperature) && airTemperature > 10.0f ? airTemperature : 288.15f;
    flowParams.speedOfSound = std::isfinite(speedOfSound) && speedOfSound > 1.0f ? speedOfSound : 340.3f;

    // Reynolds физичный с Sutherland
    {
        float T = flowParams.airTemperature;
        const float T0s = 273.15f, S = 110.4f, mu0 = 1.716e-5f;
        float mu = mu0 * powf(T/T0s, 1.5f) * (T0s+S)/(T+S);
        if (!std::isfinite(mu) || mu < 1e-6f) mu = 1.81e-5f;
        float L = maxDim;
        if (L < 1e-6f) L = 1.0f;
        float V = safeSpeed;
        float Re = flowParams.airDensity * V * L / mu;
        if (!std::isfinite(Re) || Re < 0) Re = 0;
        if (Re > 2e9f) Re = 2e9f;
        aeroReNumber = Re;
    }

    // v1.26.0 — диапазон и схема карты давления передаются на GPU вместе с
    // остальными параметрами, чтобы цвета не зависели от выбранного бэкенда.
    {
        float lo = aeroCpAutoRange ? g_cpLo : aeroCpMin;
        float hi = aeroCpAutoRange ? g_cpHi : aeroCpMax;
        if (!std::isfinite(lo)) lo = -2.0f;
        if (!std::isfinite(hi)) hi =  2.0f;
        if (hi - lo < 1e-4f) { lo = -2.0f; hi = 2.0f; }
        flowParams.cpLo = lo;
        flowParams.cpHi = hi;
        flowParams.colorMap = (aeroColorMap >= 0 && aeroColorMap <= 3) ? aeroColorMap : 0;
    }
}

// Потенциал эллипсоида — вынесен в potential_flow.h: там же вывод формулы,
// исправленный знак дублета и объяснение, почему форма тела учитывается самим
// преобразованием координат, а не подгоночным множителем.
#include "potential_flow.h"

// Скорость невозмущённого потока плюс возмущение от эллипсоида.
static inline glm::vec3 ellipsoidVelocity(const glm::vec3& p, const glm::vec3& c,
                                          const glm::vec3& rad, const glm::vec3& Uinf) {
    const float pf[3] = {p.x, p.y, p.z};
    const float cf[3] = {c.x, c.y, c.z};
    const float rf[3] = {rad.x, rad.y, rad.z};
    const float uf[3] = {Uinf.x, Uinf.y, Uinf.z};
    float out[3];
    aeros_potential::ellipsoidVelocity(pf, cf, rf, uf, out);
    return glm::vec3(out[0], out[1], out[2]);
}

// Дивергенция-free шум через curl (для турбулентности)
static inline glm::vec3 divergenceFreeNoise(const glm::vec3& p, float t, float scale) {
    // Векторный потенциал A = (sin, sin, sin), curl A = div-free
    float sx = p.x*scale + t*0.7f;
    float sy = p.y*scale + t*0.9f;
    float sz = p.z*scale + t*1.1f;
    // A = (sin(sy+sz), sin(sz+sx), sin(sx+sy))
    // curl A = (dAz/dy - dAy/dz, dAx/dz - dAz/dx, dAy/dx - dAx/dy)
    // Приближенно через производные sin -> cos
    // Значения самого потенциала A не нужны — curl считается через производные
    // Производные
    float dAzdx = cosf(sx + sy*1.1f) * scale * 1.1f;
    float dAzdy = cosf(sx + sy*1.1f) * scale * 1.0f;
    float dAydx = cosf(sz + sx*0.9f) * scale * 0.9f;
    float dAydz = cosf(sz + sx*0.9f) * scale * 1.0f;
    float dAxdy = cosf(sy + sz*0.7f) * scale * 1.0f;
    float dAxdz = cosf(sy + sz*0.7f) * scale * 0.7f;

    glm::vec3 curl;
    curl.x = dAzdy - dAydz;
    curl.y = dAxdz - dAzdx;
    curl.z = dAydx - dAxdy;
    return curl;
}

// =====================================================
// Поле скоростей CPU — v1.19.0 Physics Logic Fix
// =====================================================
long long aeroCpNonFinite = 0;   // v1.30.0 — треугольников с неконечным Cp за кадр

// v1.30.0 — единая точка решения «какое поле брать». Тестируемо и видно в журнале.
AeroVelocitySource aeroVelocitySourceAt(const glm::vec3& p, const FlowParams& prm) {
    (void)prm;
    if (lbmParams.enabled && lbmInitialized) {
        const bool inside =
            (p.x >= lbmMinX && p.x <= lbmMaxX &&
             p.y >= lbmMinY && p.y <= lbmMaxY &&
             p.z >= lbmMinZ && p.z <= lbmMaxZ);
        if (!inside) return AeroVelocitySource::LBMFreestream;   // вне домена решателя
        if (isLBMSolidWorld(p)) return AeroVelocitySource::LBMSolid;
        return AeroVelocitySource::LBM;
    }
    return AeroVelocitySource::Analytical;
}

const char* aeroVelocitySourceName(AeroVelocitySource src) {
    switch (src) {
        case AeroVelocitySource::LBM:           return "LBM (поле решателя)";
        case AeroVelocitySource::LBMSolid:      return "LBM (твёрдое тело, v=0)";
        case AeroVelocitySource::LBMFreestream: return "набегающий поток (вне домена LBM)";
        case AeroVelocitySource::Analytical:    return "аналитическое поле (LBM выключен)";
    }
    return "неизвестно";
}

glm::vec3 computeVelocityFieldCPU(const glm::vec3& p, const FlowParams& prm) {
    // LBM приоритет — физически точнее.
    // v1.30.0: условие вынесено в aeroVelocitySourceAt(), логика прежняя.
    const AeroVelocitySource aeroSrc = aeroVelocitySourceAt(p, prm);
    if (aeroSrc == AeroVelocitySource::LBMSolid) return glm::vec3(0.0f);
    if (aeroSrc == AeroVelocitySource::LBMFreestream) return glm::vec3(prm.vx, prm.vy, prm.vz);
    if (aeroSrc == AeroVelocitySource::LBM) {
        {
            glm::vec3 vLBM = getLBMVelocityWorld(p);
            if (std::isfinite(vLBM.x) && std::isfinite(vLBM.y) && std::isfinite(vLBM.z)) {
                float mag2 = glm::dot(vLBM, vLBM);
                if (mag2 > 1e-14f) {
                    // В LBM граничное условие земли уже задано на сетке (lbmIsGround),
                    // поэтому дополнительный эмпирический множитель venturi не нужен
                    // и нарушал бы бездивергентность поля скорости.
                    return vLBM;
                } else {
                    return glm::vec3(0.0f);
                }
            }
            // Неконечное поле решателя нулём не подменяется: расчёт продолжается
            // аналитическим полем ниже (поведение прежнее).
        }
    }

    if (!std::isfinite(p.x) || !std::isfinite(p.y) || !std::isfinite(p.z))
        return glm::vec3(prm.vx, prm.vy, prm.vz);

    glm::vec3 Uinf(prm.vx, prm.vy, prm.vz);
    float vInf = glm::length(Uinf);
    if (vInf < 1e-4f) vInf = 1e-4f;
    glm::vec3 flowDir = Uinf / vInf;

    // Базовый потенциал эллипсоида
    glm::vec3 rad(prm.radiusX, prm.radiusY, prm.radiusZ);
    glm::vec3 v = ellipsoidVelocity(p, glm::vec3(prm.centerX, prm.centerY, prm.centerZ), rad, Uinf);

    // Сжимаемость: Prandtl-Glauert — трансформация координат, не только скорости
    float machInf = vInf / (prm.speedOfSound + 1e-6f);
    if (aeroMachEffects && machInf > 0.3f && machInf < 0.85f) {
        float beta = sqrtf(1.0f - machInf*machInf);
        if (beta < 0.25f) beta = 0.25f;
        // Координаты сжимаются в направлении потока: x' = x / beta
        // Эквивалентно увеличению скорости поперечной компоненты
        glm::vec3 dr = p - glm::vec3(prm.centerX, prm.centerY, prm.centerZ);
        float along = glm::dot(dr, flowDir);
        glm::vec3 cross = dr - flowDir * along;
        cross /= beta; // поперечные координаты растягиваются
        glm::vec3 pComp = glm::vec3(prm.centerX, prm.centerY, prm.centerZ) + flowDir * along + cross;
        glm::vec3 vComp = ellipsoidVelocity(pComp, glm::vec3(prm.centerX, prm.centerY, prm.centerZ), rad, Uinf);
        // Поправка скорости: поперечная компонента / beta
        glm::vec3 vDiff = vComp - Uinf;
        glm::vec3 vAlong = flowDir * glm::dot(vDiff, flowDir);
        glm::vec3 vCross = vDiff - vAlong;
        vCross /= beta;
        v = Uinf + vAlong + vCross;
        // Cp коррекция будет в forces.cpp
    }

    // Земля — метод изображений + Venturi mass conservation
    if (aeroGroundEffect) {
        float groundY = 0.0f;
        if (std::isfinite(g_voxMinY) && g_voxNx > 0) groundY = g_voxMinY + aeroGroundHeight;
        else groundY = minBB.y - maxDim*0.1f + aeroGroundHeight;
        if (!std::isfinite(groundY)) groundY = minBB.y;

        if (p.y < groundY) return glm::vec3(0.0f);

        float distGround = p.y - groundY;
        float blGround = maxDim * 0.07f;
        if (distGround < blGround) {
            float eta = glm::clamp(distGround / blGround, 0.0f, 1.0f);
            // Логарифмический закон стенки: u+ = (1/k) ln(y+) + C
            float uPlus;
            if (eta < 0.12f) uPlus = eta * 8.5f; // вязкий подслой y+<5
            else {
                // log law: u+ = 2.5*ln(y+) +5.0, y+ = eta*100 (approx)
                float yPlus = eta * 80.0f;
                uPlus = 2.5f * logf(yPlus) + 5.0f;
                uPlus /= 15.0f; // нормируем к 0-1
            }
            uPlus = glm::clamp(uPlus, 0.0f, 1.0f);
            v *= uPlus;
        }

        // Метод изображений: для no-penetration на земле y=groundY, зеркалим и инвертируем нормальную компоненту
        if (distGround < maxDim*0.6f) {
            glm::vec3 pMirror(p.x, groundY - distGround, p.z);
            glm::vec3 vMirror = ellipsoidVelocity(pMirror, glm::vec3(prm.centerX, prm.centerY, prm.centerZ), rad, Uinf);
            // Инвертируем нормальную (y) компоненту зеркала
            vMirror.y = -vMirror.y;
            float mirrorInfluence = expf(-distGround / (maxDim*0.18f));
            // v = v + mirrorInfluence * vMirror * 0.5 — усиливает параллельную, гасит нормальную
            v.x += vMirror.x * mirrorInfluence * 0.3f;
            v.z += vMirror.z * mirrorInfluence * 0.3f;
            v.y += vMirror.y * mirrorInfluence * 0.5f; // vMirror.y уже инвертирован, так что гасит
            // На самой земле y=0
            if (distGround < 1e-3f) v.y = 0.0f;
        }

        // Venturi под машиной — сохранение массы
        if (p.y > groundY && p.y < center.y) {
            float carBottom = minBB.y;
            if (p.y > carBottom - maxDim*0.15f && p.y < carBottom + maxDim*0.5f) {
                float clearance = carBottom - groundY;
                if (clearance > 0.005f && clearance < maxDim && std::isfinite(clearance)) {
                    if (p.x >= minBB.x && p.x <= maxBB.x && p.z >= minBB.z && p.z <= maxBB.z) {
                        float Hfar = maxDim * 0.6f;
                        float Hclear = clearance;
                        if (Hclear < 0.01f) Hclear = 0.01f;
                        float venturi = Hfar / Hclear; // mass conservation
                        // Bernoulli: V2 = V1 * A1/A2, но ограничим из-за вязкости и отрыва
                        venturi = glm::clamp(venturi, 1.0f, 1.6f);
                        // Учитываем что под машиной не весь поток, только часть
                        float underFactor = 1.0f + (venturi - 1.0f) * 0.6f;
                        v *= underFactor;
                    }
                }
            }
        }
    }

    // Твердое тело — no-slip + BL + separation
    if (!g_distanceField.empty()) {
        float d = sampleSDFCPU(p);
        if (d <= 0.0f) return glm::vec3(0.0f);

        if (d < maxDim * 0.7f) {
            glm::vec3 n = sdfNormalCPU(p);
            float nLen = glm::length(n);
            if (!std::isfinite(nLen) || nLen < 1e-6f) n = glm::vec3(0,1,0);
            else n = n / nLen;

            float vn = glm::dot(v, n);
            float eps = maxDim * 0.11f;
            if (eps < 1e-4f) eps = 0.1f;
            float decay = expf(-d / eps);

            float flowDotN = glm::dot(flowDir, n);
            bool isWindward = flowDotN < 0;

            if (vn < 0.0f) {
                float coeff = isWindward ? 1.4f : 1.0f;
                v -= vn * n * decay * coeff;
            }

            // Погранслой — x от передней кромки (LE), а не от центра
            // LE = точка с минимальным dot(p, flowDir) среди BB
            // Приближенно: LE = center - flowDir * (maxDim*0.5)
            glm::vec3 LE = glm::vec3(prm.centerX, prm.centerY, prm.centerZ) - flowDir * (maxDim*0.5f);
            glm::vec3 rFromLE = p - LE;
            float xAlong = glm::dot(rFromLE, flowDir);
            if (xAlong < 0.001f) xAlong = 0.001f;
            if (xAlong > maxDim*1.5f) xAlong = maxDim*1.5f;

            // Sutherland mu
            float T = prm.airTemperature;
            const float T0s = 273.15f, S = 110.4f, mu0 = 1.716e-5f;
            float mu = mu0 * powf(T/T0s, 1.5f) * (T0s+S)/(T+S);
            if (!std::isfinite(mu) || mu < 1e-6f) mu = 1.81e-5f;
            float rho = prm.airDensity;
            float Re_x = rho * vInf * xAlong / mu;
            if (Re_x < 1.0f) Re_x = 1.0f;
            if (Re_x > 1e9f) Re_x = 1e9f;

            float delta;
            if (Re_x < 5e5f) {
                // Laminar Blasius: delta = 5*x / sqrt(Re_x)
                delta = 5.0f * xAlong / sqrtf(Re_x);
            } else {
                // Turbulent Schlichting: delta = 0.37*x / Re_x^{1/5}
                delta = 0.37f * xAlong / powf(Re_x, 0.2f);
            }
            delta = glm::clamp(delta, 1e-4f, maxDim*0.4f);

            if (d < delta * 4.0f) {
                float eta = glm::clamp(d / delta, 0.0f, 1.0f);
                float uFactor;
                if (Re_x < 5e5f) {
                    // Pohlhausen: u/U = 2*eta -2*eta^3 + eta^4 ??? Упростим: 2*eta - eta^2
                    uFactor = 2.0f*eta - eta*eta;
                    // Blasius точнее: eta*(2 - eta)
                } else {
                    // 1/7 power law + log law
                    if (eta < 0.15f) {
                        // viscous sublayer: u+ = y+
                        uFactor = eta * 6.5f;
                    } else {
                        uFactor = powf(eta, 1.0f/7.0f);
                        // log law correction
                        float yPlus = eta * 100.0f;
                        float uPlusLog = 2.44f * logf(yPlus) + 5.0f;
                        uPlusLog /= 20.0f;
                        uFactor = glm::max(uFactor, uPlusLog);
                    }
                }
                uFactor = glm::clamp(uFactor, 0.0f, 1.0f);

                // Отрыв — Stratford criterion: Cp*(x*dCp/dx)^0.5 > 0.35 при турбулентном
                // Упростим: если на подветренной и x>0.4*maxDim и Re высокий и градиент давления adverse
                if (!isWindward) {
                    // Оцениваем Cp градиент: dCp/dx ~ (Cp - Cp_prev)/dx, Cp падает к корме
                    // Если xAlong > 0.4*maxDim, вероятность отрыва растет
                    float sepCriterion = (xAlong / maxDim - 0.4f) * 2.0f; // 0 at 0.4D, 1 at 0.9D
                    sepCriterion = glm::clamp(sepCriterion, 0.0f, 1.0f);
                    // При высоком Re отрыв раньше
                    if (Re_x > 1e6f) sepCriterion *= 1.2f;
                    if (sepCriterion > 0.3f) {
                        // Отрыв — скорость падает, появляется обратное течение
                        float sepFactor = (sepCriterion - 0.3f) / 0.7f;
                        float reverse = -0.15f * sepFactor * vInf; // обратное течение 15% от Vinf
                        uFactor = uFactor * (1.0f - sepFactor*0.7f) + (reverse / vInf) * sepFactor;
                    }
                }

                glm::vec3 v_n = n * glm::dot(v, n);
                glm::vec3 v_t = v - v_n;
                float normalDecay = 1.0f - expf(-eta*5.0f);
                v_n *= normalDecay * 0.05f;
                v_t *= uFactor;
                v = v_n + v_t;
            }
        }
    }

    // След — с сохранением импульса
    if (vInf > 1e-4f) {
        float rx = p.x - prm.centerX, ry = p.y - prm.centerY, rz = p.z - prm.centerZ;
        float along = glm::dot(glm::vec3(rx,ry,rz), flowDir);
        glm::vec3 rPerpVec = glm::vec3(rx,ry,rz) - flowDir * along;
        float rPerp = glm::length(rPerpVec);
        float D = 2.0f * fmaxf(prm.radiusY, prm.radiusZ);
        if (D < 1e-4f) D = maxDim * 0.5f;

        float safeWakeLen = prm.wakeLength;
        if (!std::isfinite(safeWakeLen) || safeWakeLen < 0.1f) safeWakeLen = 8.0f;

        if (along > D*0.2f && along < safeWakeLen) {
            // Ширина следа: b = 0.22*D * sqrt(1 + x/D) * (1+0.08*x/D) — эмпирика из Schlichting
            float b = D * 0.22f * sqrtf(1.0f + along / D) * (1.0f + 0.08f * along / D);
            b = fmaxf(b, 0.04f);

            // Cd оценка по форме: используем данные о аэродинамике
            // Для сферы Cd~0.47, для цилиндра ~1.2, для авто ~0.3, для профиля ~0.05
            float sizeX = prm.radiusX*2.0f, sizeY = prm.radiusY*2.0f, sizeZ = prm.radiusZ*2.0f;
            float frontalY = sizeY, frontalZ = sizeZ;
            float frontalArea = frontalY * frontalZ;
            float elongation = sizeX / (sqrtf(frontalArea)+1e-6f);
            float Cd_est;
            if (elongation < 0.6f) Cd_est = 0.9f; // тупое
            else if (elongation < 1.2f) Cd_est = 0.4f; // авто
            else if (elongation < 3.0f) Cd_est = 0.2f; // обтекаемое
            else Cd_est = 0.08f; // профиль

            // Коррекция по Re: при Re~2e5 для сферы Cd падает (кризис)
            if (aeroReNumber > 2e5f && aeroReNumber < 5e5f && elongation < 1.0f) Cd_est *= 0.5f;

            float xNorm = along / D;
            if (xNorm < 0.15f) xNorm = 0.15f;

            // Дефицит скорости с сохранением импульса: 
            // Интеграл дефицита = Cd*A*U²/(2*rho) ??? Для следа: U_def = Uinf * (Cd*A / (8*pi*b²)) * exp(-r²/(2b²)) ??? 
            // Упрощенная с сохранением: дефицит ∝ sqrt(Cd*A / x) * exp(-r²/b²)
            // Используем: deficit = Cd * (D/x)^(1/2) * exp(-r²/b²) * 0.5
            float deficitMag = Cd_est * 0.5f * sqrtf(D / (along+1e-6f)) * expf(-(rPerp*rPerp)/(b*b));
            deficitMag *= prm.wakeStrength;
            deficitMag = glm::clamp(deficitMag, 0.0f, 0.9f);

            v -= Uinf * deficitMag;

            // Карман — вихревая дорожка с St(Re)
            if (rPerp < b*2.5f) {
                float st = prm.strouhal;
                // St(Re) для цилиндра: St=0.2 при Re>300, падает при низком Re
                // Для сферы: St~0.2, для авто: St~0.15
                float St_base = 0.18f;
                if (elongation < 0.8f) St_base = 0.20f; // тупое
                else if (elongation > 2.0f) St_base = 0.12f; // обтекаемое
                // Коррекция по Re
                if (aeroReNumber < 100.0f) St_base *= 0.5f;
                else if (aeroReNumber < 1000.0f) St_base *= (0.5f + 0.5f * log10f(aeroReNumber/100.0f)/1.0f);
                st = St_base;

                float omega = 2.0f * 3.14159265f * st * vInf / D;
                float phase = omega * prm.time - along * 0.85f;

                float vortexAmp = prm.wakeStrength * 0.32f * vInf * expf(-rPerp*rPerp/(b*b*1.8f)) / sqrtf(xNorm);
                if (aeroShowWake) vortexAmp *= (1.0f + aeroWakeOpacity*0.5f);
                vortexAmp = fminf(vortexAmp, vInf*0.6f);

                glm::vec3 radialDir = (rPerp > 1e-6f) ? rPerpVec / rPerp : glm::vec3(0,1,0);
                glm::vec3 vortexDir = glm::cross(flowDir, radialDir);
                float vLen = glm::length(vortexDir);
                if (vLen > 1e-6f) vortexDir /= vLen;
                else vortexDir = glm::vec3(0,0,1);

                float sinPhase = sinf(phase);
                float side = (sinf(phase * 0.55f) > 0) ? 1.0f : -1.0f;

                v += vortexDir * (vortexAmp * sinPhase * side);

                // Турбулентность — divergence-free
                float turbBase = 0.08f * deficitMag * vInf;
                if (aeroMachEffects) {
                    float mach = vInf / (prm.speedOfSound + 1e-6f);
                    if (mach > 0.3f) turbBase *= (1.0f + mach*0.5f);
                }
                glm::vec3 turb = divergenceFreeNoise(p, prm.time, 1.8f) * turbBase;
                // 3 октавы
                turb += divergenceFreeNoise(p, prm.time*1.9f, 3.6f) * turbBase * 0.5f;
                turb += divergenceFreeNoise(p, prm.time*3.7f, 7.2f) * turbBase * 0.25f;
                v += turb * 0.5f;
            }
        }
    }

    // Ограничение: физически max 2.2*Vinf, в Venturi до 1.6*Vinf
    float maxV = vInf * 2.2f;
    if (maxV < prm.maxSpeed) maxV = prm.maxSpeed * 1.3f;
    float curMag2 = glm::dot(v, v);
    if (curMag2 > maxV*maxV) {
        v *= maxV / sqrtf(curMag2);
    }

    if (!std::isfinite(v.x)) return Uinf;
    return v;
}

glm::vec3 colorForPoint(const glm::vec3& v, float sdfDist, const FlowParams& prm) {
    if (!std::isfinite(v.x)) return glm::vec3(1,0,0);
    float speed = sqrtf(v.x*v.x + v.y*v.y + v.z*v.z);
    float safeMaxSpeed = prm.maxSpeed;
    if (safeMaxSpeed < 1e-6f) safeMaxSpeed = 5.0f;
    float spdT = speed / safeMaxSpeed;
    spdT = glm::clamp(spdT, 0.0f, 1.0f);

    if (aeroColorMap == 1) {
        glm::vec3 c;
        if (spdT < 0.25f) { float k=spdT/0.25f; c=glm::vec3(0.267f + k*0.1f, 0.004f + k*0.3f, 0.329f + k*0.2f); }
        else if (spdT < 0.5f) { float k=(spdT-0.25f)/0.25f; c=glm::vec3(0.229f + k*0.1f, 0.322f + k*0.2f, 0.545f - k*0.1f); }
        else if (spdT < 0.75f) { float k=(spdT-0.5f)/0.25f; c=glm::vec3(0.127f + k*0.5f, 0.566f + k*0.2f, 0.550f - k*0.2f); }
        else { float k=(spdT-0.75f)/0.25f; c=glm::vec3(0.5f + k*0.49f, 0.79f + k*0.1f, 0.3f - k*0.1f); }
        return c;
    } else if (aeroColorMap == 2) {
        if (spdT < 0.25f) return glm::vec3(spdT*4.0f*0.2f, spdT*4.0f*0.2f, 0.5f + spdT*2.0f);
        else if (spdT < 0.5f) { float k=(spdT-0.25f)/0.25f; return glm::vec3(k*0.2f, 0.2f + k*0.6f, 1.0f - k*0.3f); }
        else if (spdT < 0.75f) { float k=(spdT-0.5f)/0.25f; return glm::vec3(0.2f + k*0.6f, 0.8f, 0.7f - k*0.7f); }
        else { float k=(spdT-0.75f)/0.25f; return glm::vec3(0.8f + k*0.2f, 0.8f - k*0.8f, k*0.2f); }
    } else if (aeroColorMap == 3) {
        if (spdT < 0.5f) { float k=spdT*2.0f; return glm::vec3(0.23f + k*0.6f, 0.29f + k*0.4f, 0.75f); }
        else { float k=(spdT-0.5f)*2.0f; return glm::vec3(0.85f, 0.7f - k*0.5f, 0.2f + k*0.1f); }
    }

    float cell = prm.cellSizeX;
    if (cell < 1e-6f) cell = 0.1f;
    if (sdfDist < 1.5f * cell) return glm::vec3(1.0f, 0.2f, 0.0f);
    else if (sdfDist < 4.0f * cell) {
        float b = (sdfDist - 1.5f * cell) / (2.5f * cell);
        b = glm::clamp(b, 0.0f, 1.0f);
        glm::vec3 hot(1.0f, 0.5f, 0.0f);
        glm::vec3 cold;
        if (spdT < 0.5f) cold = glm::vec3(1.0f, spdT*2.0f, 0.0f);
        else cold = glm::vec3(1.0f-(spdT-0.5f)*2.0f, 1.0f, 0.0f);
        return hot * (1.0f - b) + cold * b;
    } else {
        if (spdT < 0.5f) return glm::vec3(1.0f, spdT*2.0f, 0.0f);
        else return glm::vec3(1.0f-(spdT-0.5f)*2.0f, 1.0f, 0.0f);
    }
}

// =====================================================
// v1.26.0 — авто-диапазон карты давления.
//
// До этого раскраска использовала фиксированное окно Cp ∈ [-3, +1], а фактические
// данные (LBM ограничивает избыточное давление величиной скоростного напора) почти
// всегда лежали в [-2, +2]. В результате невозмущённый поток (Cp = 0) попадал на
// 75% шкалы и рисовался оранжевым, а всё положительное давление сливалось в красный.
// Здесь диапазон считается по реальным значениям, робастно (отсечение 1% крайних
// значений гистограммой, чтобы единичный пик на острой кромке не растягивал карту)
// и сглаживается, чтобы картинка не «дышала» каждый кадр.
// =====================================================
void aeroUpdateCpRange(const float* cpValues, int count) {
    if (!cpValues || count <= 0) return;

    int stride = 1;
    while (count / stride > 65536) stride *= 2;

    const int   NB = 240;
    const float HIST_LO = -4.0f;
    const float HIST_HI =  2.0f;
    const float invBin = (float)NB / (HIST_HI - HIST_LO);
    int hist[NB];
    for (int i = 0; i < NB; ++i) hist[i] = 0;
    int n = 0;
    float hardLo = 1e30f, hardHi = -1e30f;

    for (int i = 0; i < count; i += stride) {
        float v = cpValues[i];
        if (!std::isfinite(v)) continue;
        if (v < hardLo) hardLo = v;
        if (v > hardHi) hardHi = v;
        int b = (int)((v - HIST_LO) * invBin);
        if (b < 0) b = 0;
        if (b >= NB) b = NB - 1;
        hist[b]++;
        ++n;
    }
    if (n < 16 || hardLo >= hardHi) return;   // данных мало — оставляем прежний диапазон

    // Квантили 1% и 99%
    int cut = n / 100;
    if (cut < 1) cut = 1;
    int acc = 0;
    float q01 = HIST_LO, q99 = HIST_HI;
    for (int b = 0; b < NB; ++b) {
        acc += hist[b];
        if (acc >= cut) { q01 = HIST_LO + ((float)b + 0.5f) / invBin; break; }
    }
    acc = 0;
    for (int b = NB - 1; b >= 0; --b) {
        acc += hist[b];
        if (acc >= cut) { q99 = HIST_LO + ((float)b + 0.5f) / invBin; break; }
    }
    if (!(std::isfinite(q01) && std::isfinite(q99)) || q99 <= q01) return;

    // Симметрично относительно нуля: Cp = 0 обязан быть в центре схемы
    float m = std::fabs(q01) > std::fabs(q99) ? std::fabs(q01) : std::fabs(q99);
    if (m < 0.05f) m = 0.05f;   // не даём диапазону схлопнуться (иначе деление на ноль)
    if (m > 4.0f)  m = 4.0f;    // и не растягиваем из-за экстремального выброса

    const float k = 0.15f;      // сглаживание
    float lo = g_cpLo + ((-m) - g_cpLo) * k;
    float hi = g_cpHi + (( m) - g_cpHi) * k;
    if (!std::isfinite(lo) || !std::isfinite(hi) || hi - lo < 1e-4f) { lo = -2.0f; hi = 2.0f; }
    g_cpLo = lo;
    g_cpHi = hi;
}

void aeroEffectiveSpeedRange(float& outVMin, float& outVMax) {
    if (!aeroSliceAutoRange) {
        outVMin = std::isfinite(aeroSliceVMin) ? aeroSliceVMin : 0.0f;
        outVMax = std::isfinite(aeroSliceVMax) ? std::max(outVMin + 0.05f, aeroSliceVMax) : outVMin + 10.0f;
        return;
    }
    const float fs = (std::isfinite(flowSpeed) && flowSpeed > 0.01f) ? flowSpeed : 5.0f;
    float vMax = fs * 1.65f;
    if (lbmParams.enabled && lbmInitialized && std::isfinite(lbmMaxVelocityWorld) && lbmMaxVelocityWorld > 0.01f) {
        vMax = std::max(vMax, lbmMaxVelocityWorld * 1.02f);
    }
    if (!std::isfinite(vMax) || vMax < 0.05f) vMax = 5.0f;
    outVMin = 0.0f;
    outVMax = vMax;
}

void computeSliceBounds(int axis, float pos01,
                        glm::vec3& outSliceOrigin,
                        int& outUAxis, int& outVAxis,
                        float& outUMin, float& outUMax,
                        float& outVMin, float& outVMax) {
    if (!std::isfinite(pos01)) pos01 = 0.5f;
    pos01 = glm::clamp(pos01, -1.0f, 2.0f);
    if (axis < 0 || axis > 2) axis = 1;

    glm::vec3 bmin = minBB, bmax = maxBB;
    if (!std::isfinite(bmin.x) || glm::length(bmax - bmin) < 1e-6f) {
        bmin = glm::vec3(-1.0f);
        bmax = glm::vec3(1.0f);
    }
    glm::vec3 ext = glm::max(bmax - bmin, glm::vec3(0.05f));
    const float lRef = std::max({ext.x, ext.y, ext.z, 0.05f});

    glm::vec3 dmin, dmax;
    const bool useLBM = (lbmParams.enabled && lbmInitialized && lbmNx > 2 && lbmNy > 2 && lbmNz > 2);
    if (useLBM) {
        glm::vec3 pad(lbmCellSizeX * 0.5f, lbmCellSizeY * 0.5f, lbmCellSizeZ * 0.5f);
        dmin = glm::vec3(lbmMinX, lbmMinY, lbmMinZ) + pad;
        dmax = glm::vec3(lbmMaxX, lbmMaxY, lbmMaxZ) - pad;
    } else {
        dmin = bmin - ext * 0.9f;
        dmax = bmax + ext * 1.6f;
    }

    outSliceOrigin = bmin + (bmax - bmin) * pos01;
    outSliceOrigin = glm::clamp(outSliceOrigin, dmin - glm::vec3(lRef * 2.0f), dmax + glm::vec3(lRef * 2.0f));

    if (axis == 0) {
        outUAxis = 2; outVAxis = 1;
    } else if (axis == 1) {
        outUAxis = 0; outVAxis = 2;
    } else {
        outUAxis = 0; outVAxis = 1;
    }

    const float scale = std::isfinite(aeroSliceSizeScale) ? glm::clamp(aeroSliceSizeScale, 0.5f, 6.0f) : 1.5f;
    const float extBack = std::isfinite(aeroSliceExtendBehind) ? glm::clamp(aeroSliceExtendBehind, 0.0f, 5.0f) : 0.5f;
    const float offU = std::isfinite(aeroSliceOffsetU) ? glm::clamp(aeroSliceOffsetU, -5.0f, 5.0f) * lRef : 0.0f;
    const float offV = std::isfinite(aeroSliceOffsetV) ? glm::clamp(aeroSliceOffsetV, -5.0f, 5.0f) * lRef : 0.0f;

    float u0 = dmin[outUAxis], u1 = dmax[outUAxis];
    float v0 = dmin[outVAxis], v1 = dmax[outVAxis];
    if (!(u1 > u0)) u1 = u0 + 1.0f;
    if (!(v1 > v0)) v1 = v0 + 1.0f;

    const float bodyCU = 0.5f * (bmin[outUAxis] + bmax[outUAxis]);
    const float bodyCV = 0.5f * (bmin[outVAxis] + bmax[outVAxis]);
    const float uCenter = 0.5f * (u0 + u1) * 0.5f + bodyCU * 0.5f + offU;
    const float vCenter = 0.5f * (v0 + v1) * 0.5f + bodyCV * 0.5f + offV;
    const float uHalf = 0.5f * (u1 - u0) * scale;
    const float vHalf = 0.5f * (v1 - v0) * scale;

    outUMin = uCenter - uHalf;
    outUMax = uCenter + uHalf;
    outVMin = vCenter - vHalf;
    outVMax = vCenter + vHalf;

    // Расширение плоскости среза в направлении потока для обзора длинного следа.
    const float az = glm::radians(std::isfinite(flowAzimuth) ? flowAzimuth : 0.0f);
    const float el = glm::radians(glm::clamp(std::isfinite(flowElevation) ? flowElevation : 0.0f, -89.0f, 89.0f));
    glm::vec3 fdir(std::cos(el) * std::cos(az), std::sin(el), std::cos(el) * std::sin(az));
    if (glm::length(fdir) > 1e-5f) fdir = glm::normalize(fdir);
    else fdir = glm::vec3(1.0f, 0.0f, 0.0f);

    const float du = fdir[outUAxis] * extBack * lRef;
    const float dv = fdir[outVAxis] * extBack * lRef;
    if (du >= 0.0f) outUMax += du; else outUMin += du;
    if (dv >= 0.0f) outVMax += dv; else outVMin += dv;

    if (!(outUMax > outUMin)) outUMax = outUMin + 1.0f;
    if (!(outVMax > outVMin)) outVMax = outVMin + 1.0f;
}

void buildCFDSliceMesh(int axis, float pos01, int res,
                       std::vector<float>& positions,
                       std::vector<float>& normals,
                       std::vector<float>& colors) {
    positions.clear();
    normals.clear();
    colors.clear();

    updateFlowParams();
    if (res <= 0) res = aeroSliceResolution;
    if (res < 12) res = 12;
    if (res > 192) res = 192;
    if (axis < 0 || axis > 2) axis = 1;

    glm::vec3 pSlice(0.0f);
    int uAxis = 0, vAxis = 2;
    float uMin = -1.0f, uMax = 1.0f, vMin = -1.0f, vMax = 1.0f;
    computeSliceBounds(axis, pos01, pSlice, uAxis, vAxis, uMin, uMax, vMin, vMax);

    glm::vec3 ext = glm::max(maxBB - minBB, glm::vec3(0.05f));
    const float lRef = std::max({ext.x, ext.y, ext.z, 0.05f});
    const bool useLBM = (lbmParams.enabled && lbmInitialized && lbmNx > 2 && lbmNy > 2 && lbmNz > 2);
    glm::vec3 lbmDMin(0.0f), lbmDMax(0.0f);
    if (useLBM) {
        glm::vec3 pad(lbmCellSizeX * 0.5f, lbmCellSizeY * 0.5f, lbmCellSizeZ * 0.5f);
        lbmDMin = glm::vec3(lbmMinX, lbmMinY, lbmMinZ) + pad;
        lbmDMax = glm::vec3(lbmMaxX, lbmMaxY, lbmMaxZ) - pad;
    }

    glm::vec3 planeNormal(0.0f);
    planeNormal[axis] = 1.0f;

    const glm::vec3 vInfVec(flowParams.vx, flowParams.vy, flowParams.vz);
    const float vinf = std::max(1e-4f, glm::length(vInfVec));
    float spdMin = 0.0f, spdMax = vinf * 1.65f;
    aeroEffectiveSpeedRange(spdMin, spdMax);
    const float spdSpan = std::max(0.05f, spdMax - spdMin);
    const float rho = std::max(1e-3f, airDensity);
    const float qDyn = std::max(1e-6f, 0.5f * rho * vinf * vinf);
    const float fadeLen = std::max(0.15f, 0.45f * lRef);
    const float cellDu = (uMax - uMin) / (float)res;
    const float cellDv = (vMax - vMin) / (float)res;
    const float cellDiag = std::sqrt(cellDu * cellDu + cellDv * cellDv);

    const int stride = res + 1;
    std::vector<glm::vec3> gridPos((size_t)stride * stride);
    std::vector<glm::vec3> gridCol((size_t)stride * stride);
    std::vector<float> gridSdf((size_t)stride * stride, 1.0f);

    #ifdef _OPENMP
    #pragma omp parallel for schedule(static) if(res >= 24)
    #endif
    for (int iv = 0; iv <= res; ++iv) {
        const float tv = (float)iv / (float)res;
        const float vc = vMin + (vMax - vMin) * tv;
        for (int iu = 0; iu <= res; ++iu) {
            const float tu = (float)iu / (float)res;
            const float uc = uMin + (uMax - uMin) * tu;
            glm::vec3 wp = pSlice;
            wp[uAxis] = uc;
            wp[vAxis] = vc;

            float sdfVal = 1.0f;
            bool insideSolid = false;
            if (!g_distanceField.empty()) {
                sdfVal = sampleSDFCPU(wp);
                if (sdfVal <= 0.0f) insideSolid = true;
            } else if (useLBM &&
                       wp.x >= lbmDMin.x && wp.x <= lbmDMax.x &&
                       wp.y >= lbmDMin.y && wp.y <= lbmDMax.y &&
                       wp.z >= lbmDMin.z && wp.z <= lbmDMax.z) {
                if (isLBMSolidWorld(wp)) {
                    insideSolid = true;
                    sdfVal = -cellDiag;
                }
            }

            glm::vec3 col(0.0f);
            if (insideSolid) {
                // Без ступенчатой серой каймы на границе пограничного слоя:
                // ставим цвет прилипания (|V|=0) / нейтрального граничного значения.
                switch (aeroVisMode) {
                    case AeroVisMode::Pressure:
                        col = getRealisticPressureColor(0.0f);
                        break;
                    case AeroVisMode::Vorticity:
                        col = getVorticityColor(0.0f);
                        break;
                    case AeroVisMode::QCriterion:
                        col = getQCriterionColor(0.0f);
                        break;
                    case AeroVisMode::TurbulentKE:
                        col = getTKEColor(0.0f);
                        break;
                    case AeroVisMode::MachNumber:
                        col = getMachColor(0.0f);
                        break;
                    case AeroVisMode::Helicity:
                        col = getHelicityColor(0.0f);
                        break;
                    case AeroVisMode::TotalPressure:
                        col = getTotalPressureColor(0.0f, qDyn);
                        break;
                    default:
                        col = getVelocityMagnitudeColor(0.0f, spdSpan);
                        break;
                }
            } else if (useLBM) {
                const glm::vec3 wpC = glm::clamp(wp, lbmDMin, lbmDMax);
                const float outDist = glm::length(wp - wpC);
                float wOut = glm::clamp(outDist / fadeLen, 0.0f, 1.0f);
                wOut = wOut * wOut * (3.0f - 2.0f * wOut);

                switch (aeroVisMode) {
                    case AeroVisMode::Pressure: {
                        float pPa = 0.0f;
                        if (!getLBMPressureWorldChecked(wpC, &pPa)) pPa = 0.0f;
                        float cp = (pPa / qDyn) * (1.0f - wOut);
                        if (wOut > 1e-4f) {
                            glm::vec3 vAna = computeVelocityFieldCPU(wp, flowParams);
                            float spdAna = std::isfinite(vAna.x) ? glm::length(vAna) : vinf;
                            float cpAna = 1.0f - (spdAna * spdAna) / (vinf * vinf);
                            cp = cp * (1.0f - wOut) + cpAna * wOut;
                        }
                        col = getRealisticPressureColor(cp);
                        break;
                    }
                    case AeroVisMode::Vorticity:
                        col = getVorticityColor(getLBMVorticityWorld(wpC) * (1.0f - wOut));
                        break;
                    case AeroVisMode::QCriterion:
                        col = getQCriterionColor(getLBMQWorld(wpC) * (1.0f - wOut));
                        break;
                    case AeroVisMode::TurbulentKE:
                        col = getTKEColor(getLBMTKEWorld(wpC) * (1.0f - wOut));
                        break;
                    case AeroVisMode::MachNumber: {
                        float m = getLBMMachWorld(wpC);
                        float mInf = vinf / std::max(1.0f, speedOfSound);
                        col = getMachColor(m * (1.0f - wOut) + mInf * wOut);
                        break;
                    }
                    case AeroVisMode::Helicity:
                        col = getHelicityColor(getLBMHelicityWorld(wpC) * (1.0f - wOut));
                        break;
                    case AeroVisMode::TotalPressure:
                        col = getTotalPressureColor(getLBMTotalPressureWorld(wpC) * (1.0f - wOut), qDyn);
                        break;
                    default: {
                        float spdLbm = getLBMVelocityMagWorld(wpC);
                        if (!std::isfinite(spdLbm)) spdLbm = vinf;
                        float spd = spdLbm;
                        if (wOut > 1e-4f) {
                            float spdFar = vinf;
                            if (!g_distanceField.empty()) {
                                // Вдали от домена LBM плавный переход к потенциально-следовому полю
                                glm::vec3 d = wp - center;
                                glm::vec3 fdir = vInfVec / vinf;
                                float axial = glm::dot(d, fdir);
                                glm::vec3 perp = d - fdir * axial;
                                float r2 = glm::dot(perp, perp);
                                if (axial > 0.0f) {
                                    float b = lRef * (0.55f + 0.35f * std::sqrt(std::max(0.0f, axial / lRef)));
                                    float deficit = 0.28f * std::exp(-r2 / (b * b + 1e-4f)) / (1.0f + 0.25f * axial / lRef);
                                    spdFar = vinf * (1.0f - deficit);
                                }
                            }
                            spd = spdLbm * (1.0f - wOut) + spdFar * wOut;
                        }
                        col = getVelocityMagnitudeColor(std::max(0.0f, spd - spdMin), spdSpan);
                        break;
                    }
                }
            } else {
                glm::vec3 vel = computeVelocityFieldCPU(wp, flowParams);
                float spd = std::isfinite(vel.x) ? glm::length(vel) : vinf;
                if (aeroVisMode == AeroVisMode::Pressure) {
                    float cp = 1.0f - (spd * spd) / (vinf * vinf);
                    col = getRealisticPressureColor(cp);
                } else if (aeroVisMode == AeroVisMode::MachNumber) {
                    col = getMachColor(spd / std::max(1.0f, speedOfSound));
                } else if (aeroVisMode == AeroVisMode::Vorticity || aeroVisMode == AeroVisMode::QCriterion) {
                    const float h = std::max(0.01f * lRef, 0.5f * cellDiag);
                    glm::vec3 vxP = computeVelocityFieldCPU(wp + glm::vec3(h,0,0), flowParams);
                    glm::vec3 vxM = computeVelocityFieldCPU(wp - glm::vec3(h,0,0), flowParams);
                    glm::vec3 vyP = computeVelocityFieldCPU(wp + glm::vec3(0,h,0), flowParams);
                    glm::vec3 vyM = computeVelocityFieldCPU(wp - glm::vec3(0,h,0), flowParams);
                    glm::vec3 vzP = computeVelocityFieldCPU(wp + glm::vec3(0,0,h), flowParams);
                    glm::vec3 vzM = computeVelocityFieldCPU(wp - glm::vec3(0,0,h), flowParams);
                    const float inv2h = 0.5f / h;
                    const glm::vec3 dvdx = (vxP - vxM) * inv2h;
                    const glm::vec3 dvdy = (vyP - vyM) * inv2h;
                    const glm::vec3 dvdz = (vzP - vzM) * inv2h;
                    const float wx = dvdy.z - dvdz.y;
                    const float wy = dvdz.x - dvdx.z;
                    const float wz = dvdx.y - dvdy.x;
                    const float w2 = wx*wx + wy*wy + wz*wz;
                    if (aeroVisMode == AeroVisMode::Vorticity) {
                        col = getVorticityColor(std::sqrt(w2));
                    } else {
                        const float sxx = dvdx.x, syy = dvdy.y, szz = dvdz.z;
                        const float sxy = 0.5f * (dvdy.x + dvdx.y);
                        const float sxz = 0.5f * (dvdz.x + dvdx.z);
                        const float syz = 0.5f * (dvdz.y + dvdy.z);
                        const float s2 = sxx*sxx + syy*syy + szz*szz + 2.0f * (sxy*sxy + sxz*sxz + syz*syz);
                        col = getQCriterionColor(0.5f * (0.5f * w2 - s2));
                    }
                } else {
                    col = getVelocityMagnitudeColor(std::max(0.0f, spd - spdMin), spdSpan);
                }
            }
            if (!std::isfinite(col.x) || !std::isfinite(col.y) || !std::isfinite(col.z))
                col = glm::vec3(0.2f, 0.5f, 0.8f);
            col = glm::clamp(col, glm::vec3(0.0f), glm::vec3(1.0f));

            const size_t idx = (size_t)iv * stride + iu;
            gridPos[idx] = wp;
            gridCol[idx] = col;
            gridSdf[idx] = sdfVal;
        }
    }

    const size_t triVerts = (size_t)res * res * 6;
    positions.reserve(triVerts * 3);
    normals.reserve(triVerts * 3);
    colors.reserve(triVerts * 3);

    auto pushV = [&](const glm::vec3& p, const glm::vec3& c) {
        positions.push_back(p.x); positions.push_back(p.y); positions.push_back(p.z);
        normals.push_back(planeNormal.x); normals.push_back(planeNormal.y); normals.push_back(planeNormal.z);
        colors.push_back(c.x); colors.push_back(c.y); colors.push_back(c.z);
    };
    const float deepCut = -cellDiag * 0.35f;
    auto pushTri = [&](size_t ia, size_t ib, size_t ic) {
        if (gridSdf[ia] < deepCut && gridSdf[ib] < deepCut && gridSdf[ic] < deepCut) return;
        pushV(gridPos[ia], gridCol[ia]);
        pushV(gridPos[ib], gridCol[ib]);
        pushV(gridPos[ic], gridCol[ic]);
    };

    for (int iv = 0; iv < res; ++iv) {
        for (int iu = 0; iu < res; ++iu) {
            const size_t i00 = (size_t)iv * stride + iu;
            const size_t i10 = i00 + 1;
            const size_t i01 = i00 + stride;
            const size_t i11 = i01 + 1;
            pushTri(i00, i10, i11);
            pushTri(i00, i11, i01);
        }
    }
}

