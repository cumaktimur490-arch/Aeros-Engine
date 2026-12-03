// =====================================================
// Aeros Engine — аэродинамические силы LBM, контрольный объём,
// обмен импульсом и подвижные тела (6-DoF <-> LBM).
// =====================================================
#include "lbm_internal.h"

using namespace aeros_lbm_detail;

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

namespace aeros_lbm_detail {
bool computeControlVolumeForceWorldFrom(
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

} // namespace aeros_lbm_detail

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
