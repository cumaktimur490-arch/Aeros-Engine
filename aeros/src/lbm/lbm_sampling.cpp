// =====================================================
// Aeros Engine — трилинейная интерполяция и сэмплирование полей LBM.
// =====================================================
#include "lbm_internal.h"

using namespace aeros_lbm_detail;

// v1.11.0: улучшенная трилинейная интерполяция — учитывает только жидкие ячейки
glm::vec3 getLBMVelocityLB(const glm::vec3& worldPos) {
    if (!lbmInitialized) return glm::vec3(0);
    if (!std::isfinite(worldPos.x)) return glm::vec3(0);
    float fx = (worldPos.x - lbmMinX) / lbmCellSizeX;
    float fy = (worldPos.y - lbmMinY) / lbmCellSizeY;
    float fz = (worldPos.z - lbmMinZ) / lbmCellSizeZ;
    int ix = (int)std::floor(fx);
    int iy = (int)std::floor(fy);
    int iz = (int)std::floor(fz);
    float tx = fx - (float)ix, ty = fy - (float)iy, tz = fz - (float)iz;
    tx = glm::clamp(tx, 0.0f, 1.0f);
    ty = glm::clamp(ty, 0.0f, 1.0f);
    tz = glm::clamp(tz, 0.0f, 1.0f);
    if (ix < 0 || ix >= lbmNx-1 || iy < 0 || iy >= lbmNy-1 || iz < 0 || iz >= lbmNz-1) return glm::vec3(0);
    const float* uxPtr = lbmUx.data();
    const float* uyPtr = lbmUy.data();
    const float* uzPtr = lbmUz.data();
    const char* solidPtr = lbmIsSolid.data();
    const char* groundPtr = lbmIsGround.data();

    // Собираем только жидкие ячейки, игнорируем твердые
    struct Sample { glm::vec3 v; float w; };
    Sample samples[8];
    int validCount = 0;
    float totalW = 0.0f;

    auto tryFetch = [&](int x,int y,int z, float weight) {
        if (x<0||x>=lbmNx||y<0||y>=lbmNy||z<0||z>=lbmNz) return;
        int cell = (z*lbmNy + y)*lbmNx + x;
        if (cell < 0 || cell >= (int)lbmIsSolid.size()) return;
        if (solidPtr[cell] || groundPtr[cell]) return; // пропускаем твердые
        glm::vec3 vv(uxPtr[cell], uyPtr[cell], uzPtr[cell]);
        if (!std::isfinite(vv.x)) return;
        samples[validCount].v = vv;
        samples[validCount].w = weight;
        totalW += weight;
        validCount++;
    };

    float w000 = (1-tx)*(1-ty)*(1-tz);
    float w100 = tx*(1-ty)*(1-tz);
    float w010 = (1-tx)*ty*(1-tz);
    float w110 = tx*ty*(1-tz);
    float w001 = (1-tx)*(1-ty)*tz;
    float w101 = tx*(1-ty)*tz;
    float w011 = (1-tx)*ty*tz;
    float w111 = tx*ty*tz;

    tryFetch(ix,iy,iz,w000);
    tryFetch(ix+1,iy,iz,w100);
    tryFetch(ix,iy+1,iz,w010);
    tryFetch(ix+1,iy+1,iz,w110);
    tryFetch(ix,iy,iz+1,w001);
    tryFetch(ix+1,iy,iz+1,w101);
    tryFetch(ix,iy+1,iz+1,w011);
    tryFetch(ix+1,iy+1,iz+1,w111);

    if (validCount == 0) return glm::vec3(0); // все твердые — no-slip
    if (totalW < 1e-6f) return samples[0].v;

    glm::vec3 result(0);
    for (int i=0;i<validCount;++i) result += samples[i].v * (samples[i].w / totalW);
    return std::isfinite(result.x) ? result : glm::vec3(0);
}

glm::vec3 getLBMVelocityWorld(const glm::vec3& worldPos) {
    const glm::vec3 vFree(flowParams.vx, flowParams.vy, flowParams.vz);
    if (!lbmInitialized) return vFree;
    if (!std::isfinite(worldPos.x) || !std::isfinite(worldPos.y) || !std::isfinite(worldPos.z)) return vFree;

    const float pad = 2.0f * std::max({lbmCellSizeX, lbmCellSizeY, lbmCellSizeZ, 1e-6f});
    const glm::vec3 clamped(
        glm::clamp(worldPos.x, lbmMinX, lbmMaxX),
        glm::clamp(worldPos.y, lbmMinY, lbmMaxY),
        glm::clamp(worldPos.z, lbmMinZ, lbmMaxZ));
    const float distOut = glm::length(worldPos - clamped);
    if (distOut >= pad) return vFree;

    // Проверка на твердое тело — возвращаем 0, а не freestream*0.1
    if (distOut == 0.0f && isLBMSolidWorld(clamped)) return glm::vec3(0.0f);

    glm::vec3 vLB = getLBMVelocityLB(clamped);
    float mag2 = vLB.x*vLB.x + vLB.y*vLB.y + vLB.z*vLB.z;
    glm::vec3 vWorld(0.0f);
    if (mag2 >= 1e-12f) {
        float inUx, inUy, inUz;
        computeInletVelocityLB(inUx, inUy, inUz);
        float U0mag = std::sqrt(inUx*inUx + inUy*inUy + inUz*inUz);
        if (!std::isfinite(U0mag) || U0mag < 1e-6f) U0mag = 0.08f;
        float scale = sanitizeVelScale(flowSpeed, U0mag);
        vWorld = vLB * scale;
        if (!std::isfinite(vWorld.x)) vWorld = vFree;
        float maxV = flowSpeed * 2.0f; // ограничим 2*Vinf
        float mag = glm::length(vWorld);
        if (mag > maxV) vWorld *= maxV / mag;
    }

    if (distOut > 0.0f) {
        float t = distOut / pad;
        t = t * t * (3.0f - 2.0f * t);
        return glm::mix(vWorld, vFree, t);
    }
    return vWorld;
}

// =====================================================
// v1.26.0 — единый трилинейный сэмплер скалярных полей решётки.
//
// Раньше каждый аксессор считал индекс как (int)fx. Для fx = -0.4 это 0, а не -1:
// точка чуть вне расчётной области читала ячейку у её края и получала «почти
// правильные» значения, а сама карта была ступенчатой (ближайшая ячейка вместо
// интерполяции). Теперь: floor, трилинейная интерполяция, твёрдые ячейки
// исключаются с перенормировкой весов — как уже делалось для скорости.
// =====================================================
static bool sampleFieldTrilinear(const std::vector<float>& field,
                                 const glm::vec3& worldPos,
                                 bool skipSolid, float* out) {
    if (!out) return false;
    *out = 0.0f;
    if (!lbmInitialized || field.empty()) return false;
    if (!std::isfinite(worldPos.x) || !std::isfinite(worldPos.y) || !std::isfinite(worldPos.z))
        return false;
    if (lbmCellSizeX < 1e-9f || lbmCellSizeY < 1e-9f || lbmCellSizeZ < 1e-9f) return false;
    if (lbmNx < 2 || lbmNy < 2 || lbmNz < 2) return false;

    float fx = (worldPos.x - lbmMinX) / lbmCellSizeX;
    float fy = (worldPos.y - lbmMinY) / lbmCellSizeY;
    float fz = (worldPos.z - lbmMinZ) / lbmCellSizeZ;
    int ix = (int)std::floor(fx);
    int iy = (int)std::floor(fy);
    int iz = (int)std::floor(fz);
    if (ix < 0 || iy < 0 || iz < 0) return false;
    if (ix > lbmNx - 2 || iy > lbmNy - 2 || iz > lbmNz - 2) return false;

    float tx = glm::clamp(fx - (float)ix, 0.0f, 1.0f);
    float ty = glm::clamp(fy - (float)iy, 0.0f, 1.0f);
    float tz = glm::clamp(fz - (float)iz, 0.0f, 1.0f);
    const float wx[2] = { 1.0f - tx, tx };
    const float wy[2] = { 1.0f - ty, ty };
    const float wz[2] = { 1.0f - tz, tz };

    const int total = lbmNx * lbmNy * lbmNz;
    if ((int)field.size() < total) return false;
    const bool checkSolid = skipSolid && (int)lbmIsSolid.size() >= total &&
                            (int)lbmIsGround.size() >= total;

    float acc = 0.0f, wsum = 0.0f;
    for (int dz = 0; dz <= 1; ++dz) {
        for (int dy = 0; dy <= 1; ++dy) {
            for (int dx = 0; dx <= 1; ++dx) {
                int cell = ((iz + dz) * lbmNy + (iy + dy)) * lbmNx + (ix + dx);
                if (cell < 0 || cell >= total) continue;
                if (checkSolid && (lbmIsSolid[cell] || lbmIsGround[cell])) continue;
                float v = field[cell];
                if (!std::isfinite(v)) continue;
                float w = wx[dx] * wy[dy] * wz[dz];
                acc += v * w;
                wsum += w;
            }
        }
    }
    if (wsum < 1e-6f) return false;
    acc /= wsum;
    if (!std::isfinite(acc)) return false;
    *out = acc;
    return true;
}

// Давление (Па, избыточное) с трилинейной интерполяцией. Checked-вариант
// сообщает, были ли данные: это позволяет карте давления и таймлапсу отличать
// «ноль по физике» от «точки вне расчётной области».
bool getLBMPressureWorldChecked(const glm::vec3& worldPos, float* outPa) {
    return sampleFieldTrilinear(lbmPressure, worldPos, true, outPa);
}

float getLBMPressureWorld(const glm::vec3& worldPos) {
    float pa = 0.0f;
    if (getLBMPressureWorldChecked(worldPos, &pa)) return pa;
    return 0.0f;
}

float getLBMDensityWorld(const glm::vec3& worldPos) {
    float rho = 1.0f;
    if (sampleFieldTrilinear(lbmRho, worldPos, true, &rho)) return glm::clamp(rho, 0.8f, 1.2f);
    return 1.0f;
}

bool isLBMSolidWorld(const glm::vec3& worldPos) {
    if (!lbmInitialized) return false;
    if (!std::isfinite(worldPos.x) || !std::isfinite(worldPos.y) || !std::isfinite(worldPos.z))
        return false;
    if (lbmCellSizeX < 1e-9f || lbmCellSizeY < 1e-9f || lbmCellSizeZ < 1e-9f) return false;
    float fx = (worldPos.x - lbmMinX) / lbmCellSizeX;
    float fy = (worldPos.y - lbmMinY) / lbmCellSizeY;
    float fz = (worldPos.z - lbmMinZ) / lbmCellSizeZ;
    // маска твёрдого тела интерполируется nearest, но индекс обязан быть floor:
    // при (int)(-0.4) = 0 точка слева от области попадала в ячейку у её края
    int ix = (int)std::floor(fx), iy = (int)std::floor(fy), iz = (int)std::floor(fz);
    if (ix < 0 || ix >= lbmNx || iy < 0 || iy >= lbmNy || iz < 0 || iz >= lbmNz) return false;
    int cell = (iz*lbmNy + iy)*lbmNx + ix;
    if (cell < 0 || cell >= (int)lbmIsSolid.size()) return false;
    return lbmIsSolid[cell] != 0 || lbmIsGround[cell] != 0;
}

float getLBMVorticityWorld(const glm::vec3& worldPos) {
    if (!lbmInitialized || lbmVorticityMag.empty()) return 0.0f;
    float v = 0.0f;
    if (sampleFieldTrilinear(lbmVorticityMag, worldPos, true, &v)) return v;
    return 0.0f;
}

float getLBMQWorld(const glm::vec3& worldPos) {
    if (!lbmInitialized || lbmQCriterion.empty()) return 0.0f;
    float v = 0.0f;
    if (sampleFieldTrilinear(lbmQCriterion, worldPos, true, &v)) return v;
    return 0.0f;
}

float getLBMTKEWorld(const glm::vec3& worldPos) {
    if (!lbmInitialized || lbmTKEField.empty()) return 0.0f;
    float v = 0.0f;
    if (sampleFieldTrilinear(lbmTKEField, worldPos, true, &v)) return v;
    return 0.0f;
}

float getLBMVelocityMagWorld(const glm::vec3& worldPos) {
    glm::vec3 v = getLBMVelocityWorld(worldPos);
    float m = glm::length(v);
    return std::isfinite(m) ? m : 0.0f;
}

float getLBMStrainWorld(const glm::vec3& worldPos) {
    if (!lbmInitialized || lbmStrainMag.empty()) return 0.0f;
    float v = 0.0f;
    if (sampleFieldTrilinear(lbmStrainMag, worldPos, true, &v)) return v;
    return 0.0f;
}

void computeLBMVorticityAndQ() {
    computeLBMVorticityAndQImpl(nullptr);
}

namespace aeros_lbm_detail {
void computeLBMVorticityAndQImpl(LBMFieldState* st) {
    if (!lbmInitialized) return;
    int total = lbmNx * lbmNy * lbmNz;
    if (total <= 0) return;
    const int Nx = lbmNx, Ny = lbmNy, Nz = lbmNz;
    const float* uxW = (st ? st->uxW : lbmUxWorld).data();
    const float* uyW = (st ? st->uyW : lbmUyWorld).data();
    const float* uzW = (st ? st->uzW : lbmUzWorld).data();
    float* vortPtr   = (st ? st->vort     : lbmVorticityMag).data();
    float* qPtr      = (st ? st->qCrit    : lbmQCriterion).data();
    float* strainPtr = (st ? st->strain   : lbmStrainMag).data();
    // ИСПРАВЛЕНО: здесь брался ещё и float* tkePtr = lbmTKEField.data(), и в конце
    // цикла постобработка писала в него
    //     tke = 0.5f*vortMag*vortMag*0.01f + S2*0.005f;   if (tke > 10) tke = 10;
    // то есть ПЕРЕЗАПИСЫВАЛА подсеточную TKE, которую честно считает решатель
    // (модель Смагоринского, м2/с2), эвристикой от вихря и тензора скоростей
    // деформации. Единицы у них разные: |ω| и S — это 1/с и 1/с2, коэффициенты
    // 0.01 и 0.005 подобраны произвольно, потолок 10 м2/с2 отрезал реальную
    // турбулентность, а вызов каждые 30 шагов подменял поле между кадрами.
    // Постобработка теперь отвечает только за свои производные (вихрь, Q,
    // деформация) и поле TKE не трогает: смысл и единицы — в комментарии lbm.h.
    const char* solidPtr = lbmIsSolid.data();
    const char* groundPtr = lbmIsGround.data();
    float csx = lbmCellSizeX, csy = lbmCellSizeY, csz = lbmCellSizeZ;
    if (csx < 1e-6f) csx = 0.1f;
    if (csy < 1e-6f) csy = 0.1f;
    if (csz < 1e-6f) csz = 0.1f;
    float invCsx = 1.0f / csx, invCsy = 1.0f / csy, invCsz = 1.0f / csz;

    #ifdef _OPENMP
    #pragma omp parallel for collapse(2) schedule(static)
    #endif
    for (int z = 1; z < Nz-1; ++z) {
        for (int y = 1; y < Ny-1; ++y) {
            const int rowBase = (z*Ny + y)*Nx;
            const int strideY = Nx;
            const int strideZ = Nx * Ny;
            for (int x = 1; x < Nx-1; ++x) {
                const int cell = rowBase + x;
                if (solidPtr[cell] || groundPtr[cell]) { vortPtr[cell]=0; qPtr[cell]=0; continue; }

                const int xm = cell-1, xp = cell+1;
                const int ym = cell-strideY, yp = cell+strideY;
                const int zm = cell-strideZ, zp = cell+strideZ;

                float dux_dx = (uxW[xp] - uxW[xm]) * 0.5f * invCsx;
                float dux_dy = (uxW[yp] - uxW[ym]) * 0.5f * invCsy;
                float dux_dz = (uxW[zp] - uxW[zm]) * 0.5f * invCsz;
                float duy_dx = (uyW[xp] - uyW[xm]) * 0.5f * invCsx;
                float duy_dy = (uyW[yp] - uyW[ym]) * 0.5f * invCsy;
                float duy_dz = (uyW[zp] - uyW[zm]) * 0.5f * invCsz;
                float duz_dx = (uzW[xp] - uzW[xm]) * 0.5f * invCsx;
                float duz_dy = (uzW[yp] - uzW[ym]) * 0.5f * invCsy;
                float duz_dz = (uzW[zp] - uzW[zm]) * 0.5f * invCsz;

                if (!std::isfinite(dux_dx)) { vortPtr[cell]=0; qPtr[cell]=0; continue; }

                float wx = duz_dy - duy_dz;
                float wy = dux_dz - duz_dx;
                float wz = duy_dx - dux_dy;
                float vortMag = std::sqrt(wx*wx + wy*wy + wz*wz);
                if (!std::isfinite(vortMag)) vortMag = 0;
                if (vortMag > 1000.0f) vortMag = 1000.0f;
                vortPtr[cell] = vortMag;

                float Sxx = dux_dx, Syy = duy_dy, Szz = duz_dz;
                float Sxy = 0.5f*(dux_dy + duy_dx);
                float Sxz = 0.5f*(dux_dz + duz_dx);
                float Syz = 0.5f*(duy_dz + duz_dy);
                float Oxy = 0.5f*(dux_dy - duy_dx);
                float Oxz = 0.5f*(dux_dz - duz_dx);
                float Oyz = 0.5f*(duy_dz - duz_dy);

                float S2 = Sxx*Sxx + Syy*Syy + Szz*Szz + 2.0f*(Sxy*Sxy + Sxz*Sxz + Syz*Syz);
                float O2 = 2.0f*(Oxy*Oxy + Oxz*Oxz + Oyz*Oyz);
                float Q = 0.5f*(O2 - S2);
                if (!std::isfinite(Q)) Q = 0;
                if (Q > 1e6f) Q = 1e6f;
                if (Q < -1e6f) Q = -1e6f;
                qPtr[cell] = Q;
                float strain = std::sqrt(2.0f*S2);
                if (!std::isfinite(strain)) strain = 0;
                strainPtr[cell] = strain;
                // TKE здесь намеренно не считается: см. комментарий выше.
            }
        }
    }
}


} // namespace aeros_lbm_detail

float getLBMMachWorld(const glm::vec3& worldPos) {
    glm::vec3 v = getLBMVelocityWorld(worldPos);
    float mag = glm::length(v);
    if (!std::isfinite(mag)) return 0.0f;
    float a = speedOfSound;
    if (a < 1.0f) a = 340.0f;
    return mag / a;
}

float getLBMHelicityWorld(const glm::vec3& worldPos) {
    if (!lbmInitialized) return 0.0f;
    float fx = (worldPos.x - lbmMinX) / lbmCellSizeX;
    float fy = (worldPos.y - lbmMinY) / lbmCellSizeY;
    float fz = (worldPos.z - lbmMinZ) / lbmCellSizeZ;
    int ix = (int)std::floor(fx), iy = (int)std::floor(fy), iz = (int)std::floor(fz);
    if (ix <= 0 || ix >= lbmNx-1 || iy <= 0 || iy >= lbmNy-1 || iz <= 0 || iz >= lbmNz-1) return 0.0f;
    int cell = (iz*lbmNy + iy)*lbmNx + ix;
    if (cell < 0 || cell >= (int)lbmVorticityMag.size()) return 0.0f;
    glm::vec3 vel = getLBMVelocityWorld(worldPos);
    int xm = cell-1, xp = cell+1;
    int ym = cell-lbmNx, yp = cell+lbmNx;
    int zm = cell-lbmNx*lbmNy, zp = cell+lbmNx*lbmNy;
    int total = lbmNx*lbmNy*lbmNz;
    if (xm<0||xp>=total||ym<0||yp>=total||zm<0||zp>=total) return 0.0f;
    float duz_dy = (lbmUzWorld[yp] - lbmUzWorld[ym]) * 0.5f;
    float duy_dz = (lbmUyWorld[zp] - lbmUyWorld[zm]) * 0.5f;
    float dux_dz = (lbmUxWorld[zp] - lbmUxWorld[zm]) * 0.5f;
    float duz_dx = (lbmUzWorld[xp] - lbmUzWorld[xm]) * 0.5f;
    float duy_dx = (lbmUyWorld[xp] - lbmUyWorld[xm]) * 0.5f;
    float dux_dy = (lbmUxWorld[yp] - lbmUxWorld[ym]) * 0.5f;
    glm::vec3 omega(duz_dy - duy_dz, dux_dz - duz_dx, duy_dx - dux_dy);
    float helicity = glm::dot(vel, omega);
    if (!std::isfinite(helicity)) return 0.0f;
    float vMag = glm::length(vel);
    float oMag = glm::length(omega);
    if (vMag < 1e-6f || oMag < 1e-6f) return 0.0f;
    return helicity / (vMag * oMag);
}

float getLBMTotalPressureWorld(const glm::vec3& worldPos) {
    glm::vec3 v = getLBMVelocityWorld(worldPos);
    float mag2 = glm::dot(v,v);
    if (!std::isfinite(mag2)) return airPressure;
    float rho = airDensity;
    float pStatic = airPressure;
    // v1.11.0 fix: скобки для тернарного оператора
    // v1.26.0: то же трилинейное давление, что и у карты, иначе полное давление
    // «прыгало» на границах ячеек
    float lbmP = 0.0f;
    getLBMPressureWorldChecked(worldPos, &lbmP);
    pStatic += lbmP;
    float pt = pStatic + 0.5f * rho * mag2;
    return std::isfinite(pt) ? pt : airPressure;
}

