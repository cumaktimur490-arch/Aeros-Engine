// =====================================================
// Aeros Engine — цветовые карты для визуализации полей LBM.
// =====================================================
#include "lbm_internal.h"

// =====================================================
// Цветовые карты v1.26.0
//
// Карта давления переделана:
//  * диапазон берётся из фактических данных (aeroCpAutoRange) или задаётся вручную,
//    а не зашит как [-3, +1]. Данные LBM ограничены скоростным напором и почти
//    всегда лежат в [-2, +2], поэтому в старом окне невозмущённый поток (Cp = 0)
//    попадал на 75% шкалы и рисовался оранжевым, а всё сжатие сливалось в красный;
//  * схема расходящаяся: Cp = 0 — нейтральный светло-серый, разрежение — холодная
//    ветвь, сжатие — тёплая. Ноль всегда в центре, независимо от асимметрии данных;
//  * схема №2 больше не игнорируется: раньше getRealisticPressureColor обрабатывала
//    только 1 и 3, и выбор «Plasma» для давления ничего не менял.
// =====================================================
namespace {
// Линейная интерполяция по опорным цветам, t ∈ [0,1]
glm::vec3 rampColor(float t, const glm::vec3* stops, int n) {
    if (n <= 0) return glm::vec3(0.5f);
    if (n == 1) return stops[0];
    if (!(t > 0.0f)) return stops[0];
    if (!(t < 1.0f)) return stops[n-1];
    float x = t * (float)(n - 1);
    int i = (int)x;
    if (i >= n - 1) i = n - 2;
    if (i < 0) i = 0;
    float k = x - (float)i;
    glm::vec3 c = stops[i] * (1.0f - k) + stops[i+1] * k;
    if (!std::isfinite(c.x) || !std::isfinite(c.y) || !std::isfinite(c.z)) return glm::vec3(0.5f);
    return c;
}
} // namespace

glm::vec3 pressureColorInRange(float cp, float lo, float hi) {
    if (!std::isfinite(cp)) cp = 0.0f;
    if (!std::isfinite(lo) || !std::isfinite(hi) || hi - lo < 1e-4f) { lo = -2.0f; hi = 2.0f; }

    // Последовательные схемы красят по положению во всём диапазоне
    if (aeroColorMap == 1 || aeroColorMap == 2) {
        static const glm::vec3 viridis[5] = {
            glm::vec3(0.267f, 0.004f, 0.329f), glm::vec3(0.229f, 0.322f, 0.545f),
            glm::vec3(0.127f, 0.566f, 0.550f), glm::vec3(0.550f, 0.790f, 0.350f),
            glm::vec3(0.993f, 0.906f, 0.144f)
        };
        static const glm::vec3 plasma[5] = {
            glm::vec3(0.050f, 0.030f, 0.528f), glm::vec3(0.494f, 0.012f, 0.658f),
            glm::vec3(0.798f, 0.280f, 0.470f), glm::vec3(0.973f, 0.585f, 0.254f),
            glm::vec3(0.940f, 0.975f, 0.131f)
        };
        float t = glm::clamp((cp - lo) / (hi - lo), 0.0f, 1.0f);
        return rampColor(t, (aeroColorMap == 1) ? viridis : plasma, 5);
    }

    // Расходящиеся схемы: две независимые ветви от нейтрального цвета
    static const glm::vec3 neutral(0.93f, 0.93f, 0.95f);
    static const glm::vec3 coldRainbow[4] = {
        neutral, glm::vec3(0.55f, 0.82f, 0.94f), glm::vec3(0.15f, 0.45f, 0.85f), glm::vec3(0.03f, 0.10f, 0.60f)
    };
    static const glm::vec3 hotRainbow[4] = {
        neutral, glm::vec3(1.00f, 0.85f, 0.35f), glm::vec3(0.96f, 0.45f, 0.10f), glm::vec3(0.72f, 0.05f, 0.05f)
    };
    static const glm::vec3 coolCold[4] = {
        neutral, glm::vec3(0.60f, 0.79f, 0.92f), glm::vec3(0.26f, 0.45f, 0.80f), glm::vec3(0.09f, 0.15f, 0.58f)
    };
    static const glm::vec3 coolWarm[4] = {
        neutral, glm::vec3(0.96f, 0.70f, 0.60f), glm::vec3(0.86f, 0.30f, 0.22f), glm::vec3(0.55f, 0.02f, 0.10f)
    };
    const bool coolwarm = (aeroColorMap == 3);

    if (cp <= 0.0f) {
        float s = (lo < -1e-6f) ? glm::clamp(cp / lo, 0.0f, 1.0f) : 0.0f;
        return rampColor(s, coolwarm ? coolCold : coldRainbow, 4);
    }
    float s = (hi > 1e-6f) ? glm::clamp(cp / hi, 0.0f, 1.0f) : 0.0f;
    return rampColor(s, coolwarm ? coolWarm : hotRainbow, 4);
}

glm::vec3 getRealisticPressureColor(float cp) {
    float lo = aeroCpAutoRange ? g_cpLo : aeroCpMin;
    float hi = aeroCpAutoRange ? g_cpHi : aeroCpMax;
    return pressureColorInRange(cp, lo, hi);
}

glm::vec3 getVelocityMagnitudeColor(float velMag, float maxVel) {
    if (!std::isfinite(velMag)) velMag = 0;
    if (!std::isfinite(maxVel) || maxVel < 1e-6f) maxVel = 1.0f;
    float t = velMag / maxVel;
    t = glm::clamp(t, 0.0f, 1.0f);

    if (aeroColorMap == 1) {
        if (t < 0.25f) { float k=t/0.25f; return glm::vec3(0.267f, 0.004f+k*0.3f, 0.329f+k*0.2f); }
        else if (t < 0.5f) { float k=(t-0.25f)/0.25f; return glm::vec3(0.229f+k*0.0f, 0.322f+k*0.2f, 0.545f); }
        else if (t < 0.75f) { float k=(t-0.5f)/0.25f; return glm::vec3(0.127f+k*0.4f, 0.566f+k*0.2f, 0.550f-k*0.2f); }
        else { float k=(t-0.75f)/0.25f; return glm::vec3(0.5f+k*0.49f, 0.79f+k*0.1f, 0.3f); }
    } else if (aeroColorMap == 2) {
        if (t < 0.2f) return glm::vec3(t*5.0f*0.1f, t*2.0f, 0.8f);
        else if (t < 0.4f) { float k=(t-0.2f)/0.2f; return glm::vec3(0.1f+k*0.1f, 0.4f+k*0.4f, 0.8f-k*0.2f); }
        else if (t < 0.6f) { float k=(t-0.4f)/0.2f; return glm::vec3(0.2f+k*0.5f, 0.8f, 0.6f-k*0.4f); }
        else if (t < 0.8f) { float k=(t-0.6f)/0.2f; return glm::vec3(0.7f+k*0.3f, 0.8f-k*0.4f, 0.2f); }
        else { float k=(t-0.8f)/0.2f; return glm::vec3(1.0f, 0.4f-k*0.3f, k*0.1f); }
    }

    if (t < 0.15f) return glm::vec3(0, 0, 0.5f + 0.5f*(t/0.15f));
    else if (t < 0.3f) { float k=(t-0.15f)/0.15f; return glm::vec3(0, k, 1); }
    else if (t < 0.45f) { float k=(t-0.3f)/0.15f; return glm::vec3(0, 1, 1-k); }
    else if (t < 0.6f) { float k=(t-0.45f)/0.15f; return glm::vec3(k, 1, 0); }
    else if (t < 0.8f) { float k=(t-0.6f)/0.2f; return glm::vec3(1, 1-k*0.5f, 0); }
    else { float k=(t-0.8f)/0.2f; return glm::vec3(1, 0.5f-0.5f*k, k*0.3f); }
}

glm::vec3 getVorticityColor(float vortMag) {
    if (!std::isfinite(vortMag)) vortMag = 0;
    float t = glm::clamp(vortMag / 20.0f, 0.0f, 1.0f);
    if (t < 0.5f) {
        float k = t*2.0f;
        return glm::vec3(k, k, 1.0f);
    } else {
        float k = (t-0.5f)*2.0f;
        return glm::vec3(1.0f, 1.0f-k, 1.0f-k);
    }
}

glm::vec3 getQCriterionColor(float q) {
    if (!std::isfinite(q)) return glm::vec3(0.5f);
    if (q > 0) {
        float t = glm::clamp(q*10.0f, 0.0f, 1.0f);
        return glm::vec3(1.0f, 0.3f + 0.7f*(1.0f-t), 0.0f);
    } else {
        float t = glm::clamp(-q*5.0f, 0.0f, 1.0f);
        return glm::vec3(0.0f, 0.3f + 0.4f*t, 0.8f + 0.2f*t);
    }
}

glm::vec3 getTKEColor(float tke) {
    if (!std::isfinite(tke)) return glm::vec3(0.5f,0,0.5f);
    float t = glm::clamp(tke*20.0f, 0.0f, 1.0f);
    return glm::vec3(t, t*0.3f, 1.0f-t*0.5f);
}

glm::vec3 getMachColor(float mach) {
    if (!std::isfinite(mach)) return glm::vec3(0.5f);
    float t = glm::clamp(mach / 1.5f, 0.0f, 1.0f);
    if (t < 0.2f) { float k=t/0.2f; return glm::vec3(0, k*0.5f, 0.8f+0.2f*k); }
    else if (t < 0.5f) { float k=(t-0.2f)/0.3f; return glm::vec3(k*0.3f, 0.5f+0.5f*k, 1.0f-k*0.5f); }
    else if (t < 0.75f) { float k=(t-0.5f)/0.25f; return glm::vec3(0.3f+0.7f*k, 1.0f, 0.5f-k*0.5f); }
    else { float k=(t-0.75f)/0.25f; return glm::vec3(1.0f, 1.0f-k*0.8f, k*0.2f); }
}

glm::vec3 getHelicityColor(float helicity) {
    if (!std::isfinite(helicity)) return glm::vec3(0.5f);
    float t = glm::clamp(helicity*0.5f + 0.5f, 0.0f, 1.0f);
    if (t < 0.5f) {
        float k = t*2.0f;
        return glm::vec3(k, k, 1.0f);
    } else {
        float k = (t-0.5f)*2.0f;
        return glm::vec3(1.0f, 1.0f-k, 1.0f-k);
    }
}

glm::vec3 getTotalPressureColor(float pt, float ptInf) {
    if (!std::isfinite(pt) || !std::isfinite(ptInf) || ptInf < 1e-6f) return glm::vec3(0.5f);
    float ratio = pt / ptInf;
    float t = glm::clamp(ratio, 0.0f, 1.2f) / 1.2f;
    if (t < 0.3f) return glm::vec3(0, 0, 0.5f + 0.5f*(t/0.3f));
    else if (t < 0.6f) { float k=(t-0.3f)/0.3f; return glm::vec3(k*0.5f, k, 1.0f-k*0.5f); }
    else if (t < 0.85f) { float k=(t-0.6f)/0.25f; return glm::vec3(0.5f+0.5f*k, 1.0f, 0); }
    else { float k=(t-0.85f)/0.35f; return glm::vec3(1.0f, 1.0f-k*0.5f, 0); }
}

