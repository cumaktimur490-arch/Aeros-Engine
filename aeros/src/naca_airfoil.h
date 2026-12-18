#ifndef AEROS_NACA_AIRFOIL_H
#define AEROS_NACA_AIRFOIL_H
// =====================================================
// Генератор параметрических крыльев с профилем NACA 4-digit.
// Header-only модуль без зависимостей OpenGL/ImGui.
//
// Оси координат в Aeros Engine:
//   +X — вдоль потока (от передней кромки к задней)
//   +Y — вверх (подъёмная сила)
//   +Z — по размаху крыла (симметрично [-span/2; +span/2])
// =====================================================

#include <glm/glm.hpp>
#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstring>
#include <vector>

struct NacaWingConfig {
    char  code[8]     = "2412"; // 4 цифры NACA MPXX
    float rootChord   = 1.6f;   // корневая хорда, м
    float taperRatio  = 0.65f;  // сужение (c_tip / c_root)
    float span        = 5.0f;   // размах крыла, м
    float sweepDeg    = 8.0f;   // стреловидность передней кромки, град
    float twistDeg    = -2.0f;  // аэродинамическая крутка на законцовке, град
    float dihedralDeg = 2.0f;   // V-образность, град
    float aoaDeg      = 4.0f;   // угол установки/атаки, град
    int   profilePts  = 44;     // точек на одну дугу профиля (верх/низ)
    int   spanSlices  = 16;     // сечений по размаху
};

inline void nacaParseCode(const char* code, float& outM, float& outP, float& outT) {
    char d[4] = {'2', '4', '1', '2'};
    if (code) {
        int n = 0;
        for (int i = 0; code[i] && n < 4; ++i) {
            if (std::isdigit((unsigned char)code[i])) d[n++] = code[i];
        }
        if (n < 4) {
            d[0] = '2'; d[1] = '4'; d[2] = '1'; d[3] = '2';
        }
    }
    outM = (float)(d[0] - '0') * 0.01f;
    outP = (float)(d[1] - '0') * 0.1f;
    outT = (float)((d[2] - '0') * 10 + (d[3] - '0')) * 0.01f;
    outT = std::clamp(outT, 0.02f, 0.40f);
    if (outM > 0.0f && (outP < 0.05f || outP > 0.95f)) outP = 0.4f;
}

// Замкнутая формула толщины NACA 4-digit (-0.1036 * x^4 => y_t(1) == 0).
inline float nacaHalfThickness(float x, float t) {
    x = std::clamp(x, 0.0f, 1.0f);
    const float x2 = x * x;
    const float x3 = x2 * x;
    const float x4 = x3 * x;
    return 5.0f * t * (0.2969f * std::sqrt(x) - 0.1260f * x - 0.3516f * x2 + 0.2843f * x3 - 0.1036f * x4);
}

inline void nacaSectionPoint(float x, float m, float p, float t, bool upper,
                             float& outX, float& outY) {
    x = std::clamp(x, 0.0f, 1.0f);
    const float yt = nacaHalfThickness(x, t);
    float yc = 0.0f;
    float dyc = 0.0f;
    if (m > 1e-5f && p > 1e-4f && p < 1.0f - 1e-4f) {
        if (x < p) {
            yc = (m / (p * p)) * (2.0f * p * x - x * x);
            dyc = (2.0f * m / (p * p)) * (p - x);
        } else {
            const float omp = 1.0f - p;
            yc = (m / (omp * omp)) * ((1.0f - 2.0f * p) + 2.0f * p * x - x * x);
            dyc = (2.0f * m / (omp * omp)) * (p - x);
        }
    }
    const float theta = std::atan(dyc);
    const float s = upper ? 1.0f : -1.0f;
    outX = x - s * yt * std::sin(theta);
    outY = yc + s * yt * std::cos(theta);
}

inline bool nacaBuildWingMesh(const NacaWingConfig& rawCfg,
                              std::vector<float>& outVertices,
                              std::vector<float>& outNormals) {
    outVertices.clear();
    outNormals.clear();

    NacaWingConfig cfg = rawCfg;
    cfg.rootChord  = std::clamp(cfg.rootChord, 0.05f, 50.0f);
    cfg.taperRatio = std::clamp(cfg.taperRatio, 0.10f, 2.0f);
    cfg.span       = std::clamp(cfg.span, 0.10f, 100.0f);
    cfg.sweepDeg   = std::clamp(cfg.sweepDeg, -45.0f, 65.0f);
    cfg.twistDeg   = std::clamp(cfg.twistDeg, -20.0f, 20.0f);
    cfg.dihedralDeg = std::clamp(cfg.dihedralDeg, -20.0f, 25.0f);
    cfg.aoaDeg     = std::clamp(cfg.aoaDeg, -30.0f, 30.0f);
    cfg.profilePts = std::clamp(cfg.profilePts, 12, 128);
    cfg.spanSlices = std::clamp(cfg.spanSlices, 2, 64);
    if ((cfg.spanSlices & 1) != 0) cfg.spanSlices += 1; // точное корневое сечение по центру z=0

    float m = 0.02f, p = 0.4f, t = 0.12f;
    nacaParseCode(cfg.code, m, p, t);

    // Замкнутый контур: nPts = 2 * profilePts точек (без дублирования TE и LE).
    // Идём: верхняя дуга от TE (k=0, x=1) -> LE (k=profilePts, x=0) -> нижняя дуга -> обратно к TE.
    const int nSide = cfg.profilePts;
    const int nLoop = 2 * nSide;
    std::vector<glm::vec2> baseLoop(nLoop);
    for (int k = 0; k < nSide; ++k) {
        // Косинусное сгущение у передней и задней кромок
        const float beta = 3.14159265358979f * (float)k / (float)nSide;
        const float x = 0.5f * (1.0f + std::cos(beta)); // 1 -> 0 (исключая 0)
        float px = 0.0f, py = 0.0f;
        nacaSectionPoint(x, m, p, t, true, px, py);
        baseLoop[k] = glm::vec2(px, py);
    }
    for (int k = 0; k < nSide; ++k) {
        const float beta = 3.14159265358979f * (float)k / (float)nSide;
        const float x = 0.5f * (1.0f - std::cos(beta)); // 0 -> 1 (исключая 1)
        float px = 0.0f, py = 0.0f;
        nacaSectionPoint(x, m, p, t, false, px, py);
        baseLoop[nSide + k] = glm::vec2(px, py);
    }

    const int nS = cfg.spanSlices;
    const float halfSpan = 0.5f * cfg.span;
    const float tanSweep = std::tan(glm::radians(cfg.sweepDeg));
    const float tanDihed = std::tan(glm::radians(cfg.dihedralDeg));
    const float aoaRad   = glm::radians(cfg.aoaDeg);
    const float cosA = std::cos(aoaRad);
    const float sinA = std::sin(aoaRad);

    // Сетка вершин: (nS + 1) x nLoop
    std::vector<glm::vec3> grid((size_t)(nS + 1) * (size_t)nLoop);
    std::vector<glm::vec3> sliceCenter(nS + 1);
    for (int s = 0; s <= nS; ++s) {
        const float etaSigned = -1.0f + 2.0f * (float)s / (float)nS; // -1 .. +1
        const float eta = std::fabs(etaSigned);                       // 0 (корень) .. 1 (законцовка)
        const float z = etaSigned * halfSpan;
        const float yAbs = eta * halfSpan;
        const float chord = cfg.rootChord * (1.0f + (cfg.taperRatio - 1.0f) * eta);
        const float leX = -0.25f * cfg.rootChord + yAbs * tanSweep;
        const float leY = yAbs * tanDihed;
        const float twistRad = glm::radians(cfg.twistDeg * eta);
        const float totalPitch = aoaRad + twistRad;
        const float cP = std::cos(totalPitch);
        const float sP = std::sin(totalPitch);

        glm::vec3 acc(0.0f);
        for (int u = 0; u < nLoop; ++u) {
            const float lx = (baseLoop[u].x - 0.25f) * chord;
            const float ly = baseLoop[u].y * chord;
            // Положительный угол атаки поднимает нос (+Y при lx < 0) и опускает хвост (-Y при lx > 0):
            //   wx = lx * cos(a) + ly * sin(a)
            //   wy = -lx * sin(a) + ly * cos(a)
            const float rx = lx * cP + ly * sP + 0.25f * chord;
            const float ry = -lx * sP + ly * cP;
            const float wx = leX + rx;
            const float wy = leY + ry;
            // Общий поворот по AoA уже учтён в totalPitch; при ненулевой стреловидности выровняем относительно корня:
            (void)cosA; (void)sinA;
            const glm::vec3 pt(wx, wy, z);
            grid[(size_t)s * (size_t)nLoop + (size_t)u] = pt;
            acc += pt;
        }
        sliceCenter[s] = acc / (float)nLoop;
    }

    auto pushTri = [&](const glm::vec3& a, const glm::vec3& b, const glm::vec3& c) {
        glm::vec3 n = glm::cross(b - a, c - a);
        const float len = glm::length(n);
        if (!(len > 1e-12f) || !std::isfinite(len)) return;
        n /= len;
        outVertices.push_back(a.x); outVertices.push_back(a.y); outVertices.push_back(a.z);
        outVertices.push_back(b.x); outVertices.push_back(b.y); outVertices.push_back(b.z);
        outVertices.push_back(c.x); outVertices.push_back(c.y); outVertices.push_back(c.z);
        for (int k = 0; k < 3; ++k) {
            outNormals.push_back(n.x); outNormals.push_back(n.y); outNormals.push_back(n.z);
        }
    };

    const size_t approxTris = (size_t)nS * (size_t)nLoop * 2u + (size_t)nLoop * 2u;
    outVertices.reserve(approxTris * 9u);
    outNormals.reserve(approxTris * 9u);

    // Боковая обшивка крыла
    for (int s = 0; s < nS; ++s) {
        for (int u = 0; u < nLoop; ++u) {
            const int uNext = (u + 1) % nLoop;
            const glm::vec3& p00 = grid[(size_t)s * (size_t)nLoop + (size_t)u];
            const glm::vec3& p10 = grid[(size_t)s * (size_t)nLoop + (size_t)uNext];
            const glm::vec3& p11 = grid[(size_t)(s + 1) * (size_t)nLoop + (size_t)uNext];
            const glm::vec3& p01 = grid[(size_t)(s + 1) * (size_t)nLoop + (size_t)u];
            pushTri(p00, p10, p11);
            pushTri(p00, p11, p01);
        }
    }

    // Герметичные торцевые заглушки (z = -halfSpan и z = +halfSpan)
    const glm::vec3& cLeft = sliceCenter[0];
    const glm::vec3& cRight = sliceCenter[nS];
    for (int u = 0; u < nLoop; ++u) {
        const int uNext = (u + 1) % nLoop;
        pushTri(cLeft, grid[(size_t)uNext], grid[(size_t)u]);
        pushTri(cRight,
                grid[(size_t)nS * (size_t)nLoop + (size_t)u],
                grid[(size_t)nS * (size_t)nLoop + (size_t)uNext]);
    }

    return !outVertices.empty();
}

#endif // AEROS_NACA_AIRFOIL_H
