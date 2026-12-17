#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#endif

#include <glad/glad.h>
#include <GLFW/glfw3.h>
#include <glm/glm.hpp>
#include <glm/gtc/constants.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/type_ptr.hpp>
#include <cmath>
#include <chrono>
#include <iostream>
#include <vector>
#include <cstring>

#include "globals.h"
#include "gl_utils.h"
#include "forces.h"
#include "flow_field.h"
#include "lbm.h"
#include "atmosphere.h"
#include "interesting.h"
#include "camera_benchmark.h"
#include "phys_sim.h"

// =====================================================
// Компиляция шейдерной программы с проверкой ошибок — v1.9.0 улучшено
// =====================================================
unsigned int compileProgram(const char* vsSrc, const char* fsSrc) {
    if (!vsSrc || !fsSrc) {
        std::cerr << "[Shader] Null source provided" << std::endl;
        return 0;
    }
    if (strlen(vsSrc) < 10 || strlen(fsSrc) < 10) {
        std::cerr << "[Shader] Source too short" << std::endl;
        return 0;
    }
    auto check = [](unsigned int obj, bool isShader) -> bool {
        GLint ok = 0;
        char log[4096] = {0};
        if (isShader) {
            glGetShaderiv(obj, GL_COMPILE_STATUS, &ok);
            if (!ok) glGetShaderInfoLog(obj, sizeof(log), nullptr, log);
        } else {
            glGetProgramiv(obj, GL_LINK_STATUS, &ok);
            if (!ok) glGetProgramInfoLog(obj, sizeof(log), nullptr, log);
        }
        if (!ok) {
            std::cerr << "[Shader] Error: " << log << std::endl;
#ifdef _WIN32
            MessageBoxA(nullptr, log, "Shader compile/link error", MB_ICONERROR);
#endif
        }
        return ok != 0;
    };

    unsigned int vs = glCreateShader(GL_VERTEX_SHADER);
    glShaderSource(vs, 1, &vsSrc, nullptr);
    glCompileShader(vs);
    unsigned int fs = glCreateShader(GL_FRAGMENT_SHADER);
    glShaderSource(fs, 1, &fsSrc, nullptr);
    glCompileShader(fs);

    if (!check(vs, true) || !check(fs, true)) {
        glDeleteShader(vs); glDeleteShader(fs);
        return 0;
    }

    unsigned int prog = glCreateProgram();
    glAttachShader(prog, vs);
    glAttachShader(prog, fs);
    glLinkProgram(prog);
    glDeleteShader(vs); glDeleteShader(fs);

    if (!check(prog, false)) {
        glDeleteProgram(prog);
        return 0;
    }
    glValidateProgram(prog);
    GLint valid = 0;
    glGetProgramiv(prog, GL_VALIDATE_STATUS, &valid);
    if (!valid) {
        char vLog[1024] = {0};
        glGetProgramInfoLog(prog, sizeof(vLog), nullptr, vLog);
        std::cerr << "[Shader] Validation warning: " << vLog << std::endl;
    }
    return prog;
}

// =====================================================
// BBox, оси — v1.9.0 с проверками
// =====================================================
void createBoundingBoxVAO() {
    if (bboxVAO == 0) glGenVertexArrays(1, &bboxVAO);
    if (bboxVBO == 0) glGenBuffers(1, &bboxVBO);
    glm::vec3 bmin = minBB, bmax = maxBB;
    if (!std::isfinite(bmin.x) || !std::isfinite(bmax.x) || glm::length(bmax-bmin) < 1e-6f) {
        bmin = glm::vec3(-1); bmax = glm::vec3(1);
    }
    float v[] = {
        bmin.x,bmin.y,bmin.z, bmax.x,bmin.y,bmin.z,
        bmax.x,bmin.y,bmin.z, bmax.x,bmax.y,bmin.z,
        bmax.x,bmax.y,bmin.z, bmin.x,bmax.y,bmin.z,
        bmin.x,bmax.y,bmin.z, bmin.x,bmin.y,bmin.z,
        bmin.x,bmin.y,bmax.z, bmax.x,bmin.y,bmax.z,
        bmax.x,bmin.y,bmax.z, bmax.x,bmax.y,bmax.z,
        bmax.x,bmax.y,bmax.z, bmin.x,bmax.y,bmax.z,
        bmin.x,bmax.y,bmax.z, bmin.x,bmin.y,bmax.z,
        bmin.x,bmin.y,bmin.z, bmin.x,bmin.y,bmax.z,
        bmax.x,bmin.y,bmin.z, bmax.x,bmin.y,bmax.z,
        bmax.x,bmax.y,bmin.z, bmax.x,bmax.y,bmax.z,
        bmin.x,bmax.y,bmin.z, bmin.x,bmax.y,bmax.z
    };
    glBindVertexArray(bboxVAO);
    glBindBuffer(GL_ARRAY_BUFFER, bboxVBO);
    glBufferData(GL_ARRAY_BUFFER, sizeof(v), v, GL_STATIC_DRAW);
    glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, 3*sizeof(float), (void*)0);
    glEnableVertexAttribArray(0);
    glBindVertexArray(0);
}

void createAxesVAO(float size) {
    if (size < 1e-6f || !std::isfinite(size)) size = 1.0f;
    if (axesVAO == 0) glGenVertexArrays(1, &axesVAO);
    if (axesVBO == 0) glGenBuffers(1, &axesVBO);
    float v[] = {
        0,0,0, size,0,0,
        0,0,0, 0,size,0,
        0,0,0, 0,0,size
    };
    glBindVertexArray(axesVAO);
    glBindBuffer(GL_ARRAY_BUFFER, axesVBO);
    glBufferData(GL_ARRAY_BUFFER, sizeof(v), v, GL_STATIC_DRAW);
    glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, 3*sizeof(float), (void*)0);
    glEnableVertexAttribArray(0);
    glBindVertexArray(0);
}

// =====================================================
// Эллипсоид — v1.9.0 улучшено, меньше дегенератов на полюсах
// =====================================================
void createObstacleSphere(int stacks, int slices) {
    if (stacks < 3) stacks = 3;
    if (slices < 3) slices = 3;
    if (stacks > 128) stacks = 128;
    if (slices > 128) slices = 128;
    if (obstacleVAO == 0) glGenVertexArrays(1, &obstacleVAO);
    if (obstacleVBO == 0) glGenBuffers(1, &obstacleVBO);
    if (obstacleEBO == 0) glGenBuffers(1, &obstacleEBO);
    std::vector<float> v;
    std::vector<unsigned int> idx;
    v.reserve((stacks+1)*(slices+1)*6);
    idx.reserve(stacks*slices*6);
    for (int i = 0; i <= stacks; ++i) {
        float phi = glm::pi<float>() * (float)i / stacks;
        float y = cosf(phi), r = sinf(phi);
        for (int j = 0; j <= slices; ++j) {
            float theta = 2.0f * glm::pi<float>() * (float)j / slices;
            float x = r * cosf(theta);
            float z = r * sinf(theta);
            // Avoid degenerate normals at poles
            glm::vec3 normal(x, y, z);
            float nLen = glm::length(normal);
            if (nLen > 1e-6f) normal /= nLen;
            else normal = glm::vec3(0, (y>0?1:-1), 0);
            v.push_back(x); v.push_back(y); v.push_back(z);
            v.push_back(normal.x); v.push_back(normal.y); v.push_back(normal.z);
        }
    }
    for (int i = 0; i < stacks; ++i)
        for (int j = 0; j < slices; ++j) {
            int a = i*(slices+1)+j;
            int b = a + slices + 1;
            // Skip degenerate at poles where triangle area ~0
            if (i == 0) {
                idx.push_back(a); idx.push_back(b); idx.push_back(a+1);
            } else if (i == stacks-1) {
                idx.push_back(a); idx.push_back(b); idx.push_back(a+1);
            } else {
                idx.push_back(a); idx.push_back(b); idx.push_back(a+1);
                idx.push_back(a+1); idx.push_back(b); idx.push_back(b+1);
            }
        }
    obstacleIndexCount = (int)idx.size();
    glBindVertexArray(obstacleVAO);
    glBindBuffer(GL_ARRAY_BUFFER, obstacleVBO);
    glBufferData(GL_ARRAY_BUFFER, v.size()*sizeof(float), v.data(), GL_STATIC_DRAW);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, obstacleEBO);
    glBufferData(GL_ELEMENT_ARRAY_BUFFER, idx.size()*sizeof(unsigned int), idx.data(), GL_STATIC_DRAW);
    glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, 6*sizeof(float), (void*)0);
    glEnableVertexAttribArray(0);
    glVertexAttribPointer(1, 3, GL_FLOAT, GL_FALSE, 6*sizeof(float), (void*)(3*sizeof(float)));
    glEnableVertexAttribArray(1);
    glBindVertexArray(0);
}

// =====================================================
// Ground plane (для авто — фото 2,5) — v1.9.0 улучшено
// =====================================================
void createGroundPlane(float size) {
    if (size < 1e-6f || !std::isfinite(size)) size = 10.0f;
    if (size > 1000.0f) size = 1000.0f;
    if (groundVAO == 0) glGenVertexArrays(1, &groundVAO);
    if (groundVBO == 0) glGenBuffers(1, &groundVBO);
    if (groundEBO == 0) glGenBuffers(1, &groundEBO);

    float half = size * 0.5f;
    float y = 0.0f;
    float verts[] = {
        -half, y, -half,  0,1,0,
         half, y, -half,  0,1,0,
         half, y,  half,  0,1,0,
        -half, y,  half,  0,1,0
    };
    unsigned int indices[] = {0,1,2, 0,2,3};

    groundIndexCount = 6;
    glBindVertexArray(groundVAO);
    glBindBuffer(GL_ARRAY_BUFFER, groundVBO);
    glBufferData(GL_ARRAY_BUFFER, sizeof(verts), verts, GL_STATIC_DRAW);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, groundEBO);
    glBufferData(GL_ELEMENT_ARRAY_BUFFER, sizeof(indices), indices, GL_STATIC_DRAW);
    glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, 6*sizeof(float), (void*)0);
    glEnableVertexAttribArray(0);
    glVertexAttribPointer(1, 3, GL_FLOAT, GL_FALSE, 6*sizeof(float), (void*)(3*sizeof(float)));
    glEnableVertexAttribArray(1);
    glBindVertexArray(0);
}

void createGrid(float size, int divisions) {
    if (size < 1e-6f) size = 10.0f;
    if (size > 1000.0f) size = 1000.0f;
    if (divisions < 1) divisions = 10;
    if (divisions > 100) divisions = 100;
    if (gridVAO == 0) glGenVertexArrays(1, &gridVAO);
    if (gridVBO == 0) glGenBuffers(1, &gridVBO);

    std::vector<float> lines;
    lines.reserve((divisions+1)*4*3);
    float half = size*0.5f;
    float step = size / divisions;
    for (int i = 0; i <= divisions; ++i) {
        float pos = -half + i*step;
        lines.push_back(pos); lines.push_back(0); lines.push_back(-half);
        lines.push_back(pos); lines.push_back(0); lines.push_back(half);
        lines.push_back(-half); lines.push_back(0); lines.push_back(pos);
        lines.push_back(half); lines.push_back(0); lines.push_back(pos);
    }
    glBindVertexArray(gridVAO);
    glBindBuffer(GL_ARRAY_BUFFER, gridVBO);
    glBufferData(GL_ARRAY_BUFFER, lines.size()*sizeof(float), lines.data(), GL_STATIC_DRAW);
    glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, 3*sizeof(float), (void*)0);
    glEnableVertexAttribArray(0);
    glBindVertexArray(0);
}

void createSlicePlane(int axis, float pos01) {
    struct SliceOutlineCache {
        unsigned int vao = 0;
        int axis = -1;
        float pos = -1.0f;
        float sizeScale = -1.0f;
        float extendBehind = -1.0f;
        float offU = 9999.0f;
        float offV = 9999.0f;
        glm::vec3 bmin = glm::vec3(0.0f);
        glm::vec3 bmax = glm::vec3(0.0f);
    };
    static SliceOutlineCache s_ol;
    if (sliceVAO == 0) glGenVertexArrays(1, &sliceVAO);
    if (sliceVBO == 0) glGenBuffers(1, &sliceVBO);
    if (s_ol.vao == sliceVAO &&
        s_ol.axis == axis &&
        std::fabs(s_ol.pos - pos01) < 1e-5f &&
        std::fabs(s_ol.sizeScale - aeroSliceSizeScale) < 1e-5f &&
        std::fabs(s_ol.extendBehind - aeroSliceExtendBehind) < 1e-5f &&
        std::fabs(s_ol.offU - aeroSliceOffsetU) < 1e-5f &&
        std::fabs(s_ol.offV - aeroSliceOffsetV) < 1e-5f &&
        s_ol.bmin == minBB && s_ol.bmax == maxBB) {
        return;
    }

    glm::vec3 pSlice(0.0f);
    int uAxis = 0, vAxis = 2;
    float uMin = -1.0f, uMax = 1.0f, vMin = -1.0f, vMax = 1.0f;
    computeSliceBounds(axis, pos01, pSlice, uAxis, vAxis, uMin, uMax, vMin, vMax);

    glm::vec3 c[4] = { pSlice, pSlice, pSlice, pSlice };
    c[0][uAxis] = uMin; c[0][vAxis] = vMin;
    c[1][uAxis] = uMax; c[1][vAxis] = vMin;
    c[2][uAxis] = uMax; c[2][vAxis] = vMax;
    c[3][uAxis] = uMin; c[3][vAxis] = vMax;

    float verts[12] = {
        c[0].x, c[0].y, c[0].z,
        c[1].x, c[1].y, c[1].z,
        c[2].x, c[2].y, c[2].z,
        c[3].x, c[3].y, c[3].z
    };
    glBindVertexArray(sliceVAO);
    glBindBuffer(GL_ARRAY_BUFFER, sliceVBO);
    glBufferData(GL_ARRAY_BUFFER, sizeof(verts), verts, GL_DYNAMIC_DRAW);
    glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, 3*sizeof(float), (void*)0);
    glEnableVertexAttribArray(0);
    glBindVertexArray(0);

    s_ol.vao = sliceVAO;
    s_ol.axis = axis;
    s_ol.pos = pos01;
    s_ol.sizeScale = aeroSliceSizeScale;
    s_ol.extendBehind = aeroSliceExtendBehind;
    s_ol.offU = aeroSliceOffsetU;
    s_ol.offV = aeroSliceOffsetV;
    s_ol.bmin = minBB;
    s_ol.bmax = maxBB;
}

static unsigned int s_sliceMeshVAO = 0;
static unsigned int s_sliceMeshPosVBO = 0;
static unsigned int s_sliceMeshNormVBO = 0;
static unsigned int s_sliceMeshColVBO = 0;
static int s_sliceMeshVertCount = 0;

// v1.47.0 — GPU 3D-Texture CFD Slice + Line Integral Convolution (LIC)
static unsigned int s_gpuSliceProg = 0;
static unsigned int s_gpuSliceVAO = 0;
static unsigned int s_gpuSliceVBO = 0;
static unsigned int s_gpuVolTex = 0;
static unsigned int s_gpuSolidTex = 0;
static int s_gpuVolNx = 0, s_gpuVolNy = 0, s_gpuVolNz = 0;
static int s_gpuVolStep = -999;
static int s_gpuVolVisMode = -1;
static int s_gpuVolVertCount = -1;

static bool ensureGpuSliceResources() {
    if (s_gpuSliceProg != 0) return true;
    static const char* kVS = R"GLSL(#version 330 core
layout (location = 0) in vec3 aPos;
uniform mat4 model;
uniform mat4 view;
uniform mat4 projection;
out vec3 vWorldPos;
void main() {
    vWorldPos = aPos;
    gl_Position = projection * view * model * vec4(aPos, 1.0);
}
)GLSL";

    static const char* kFS = R"GLSL(#version 330 core
in vec3 vWorldPos;
out vec4 FragColor;

uniform sampler3D uVolTex;
uniform sampler3D uSolidTex;
uniform vec3 uDomainMin;
uniform vec3 uDomainMax;
uniform int  uColorMap;
uniform float uValMin;
uniform float uValMax;
uniform float uAlpha;
uniform int  uEnableLIC;
uniform int  uUAxis;
uniform int  uVAxis;
uniform float uLicScale;
uniform float uFarVal;

float hash21(vec2 p) {
    p = fract(p * vec2(123.34, 456.21));
    p += dot(p, p + 45.32);
    return fract(p.x * p.y);
}

float valueNoise2D(vec2 p) {
    vec2 i = floor(p);
    vec2 f = fract(p);
    vec2 u = f * f * (3.0 - 2.0 * f);
    float a = hash21(i);
    float b = hash21(i + vec2(1.0, 0.0));
    float c = hash21(i + vec2(0.0, 1.0));
    float d = hash21(i + vec2(1.0, 1.0));
    return mix(mix(a, b, u.x), mix(c, d, u.x), u.y);
}

vec3 evalColormap(float t, int cmap) {
    t = clamp(t, 0.0, 1.0);
    if (cmap == 1) { // Viridis
        vec3 c0 = vec3(0.267, 0.004, 0.329);
        vec3 c1 = vec3(0.229, 0.322, 0.545);
        vec3 c2 = vec3(0.127, 0.566, 0.550);
        vec3 c3 = vec3(0.500, 0.790, 0.300);
        vec3 c4 = vec3(0.993, 0.906, 0.144);
        if (t < 0.25) return mix(c0, c1, t * 4.0);
        if (t < 0.50) return mix(c1, c2, (t - 0.25) * 4.0);
        if (t < 0.75) return mix(c2, c3, (t - 0.50) * 4.0);
        return mix(c3, c4, (t - 0.75) * 4.0);
    } else if (cmap == 2) { // Parula-like
        if (t < 0.25) return vec3(t * 0.8, t * 0.8, 0.5 + t * 2.0);
        if (t < 0.50) { float k = (t - 0.25) * 4.0; return vec3(k * 0.2, 0.2 + k * 0.6, 1.0 - k * 0.3); }
        if (t < 0.75) { float k = (t - 0.50) * 4.0; return vec3(0.2 + k * 0.6, 0.8, 0.7 - k * 0.7); }
        float k = (t - 0.75) * 4.0; return vec3(0.8 + k * 0.2, 0.8 - k * 0.8, k * 0.2);
    } else if (cmap == 3) { // Coolwarm
        vec3 cold = vec3(0.23, 0.30, 0.75);
        vec3 mid  = vec3(0.88, 0.88, 0.90);
        vec3 warm = vec3(0.85, 0.20, 0.18);
        return (t < 0.5) ? mix(cold, mid, t * 2.0) : mix(mid, warm, (t - 0.5) * 2.0);
    }
    // Rainbow / Jet
    vec3 a = vec3(0.08, 0.24, 0.85);
    vec3 b = vec3(0.05, 0.78, 0.82);
    vec3 c = vec3(0.18, 0.86, 0.25);
    vec3 d = vec3(0.95, 0.82, 0.10);
    vec3 e = vec3(0.92, 0.16, 0.08);
    if (t < 0.25) return mix(a, b, t * 4.0);
    if (t < 0.50) return mix(b, c, (t - 0.25) * 4.0);
    if (t < 0.75) return mix(c, d, (t - 0.50) * 4.0);
    return mix(d, e, (t - 0.75) * 4.0);
}

void main() {
    vec3 span = max(uDomainMax - uDomainMin, vec3(1e-5));
    vec3 uvw = (vWorldPos - uDomainMin) / span;
    vec3 uvwC = clamp(uvw, vec3(0.0), vec3(1.0));

    float solid = texture(uSolidTex, uvwC).r;
    if (solid > 0.55 && all(greaterThanEqual(uvw, vec3(0.0))) && all(lessThanEqual(uvw, vec3(1.0)))) {
        discard;
    }

    vec4 fld = texture(uVolTex, uvwC);
    vec3 dOut = max(vec3(0.0), max(uDomainMin - vWorldPos, vWorldPos - uDomainMax));
    float fade = smoothstep(0.0, 0.35 * max(span.x, max(span.y, span.z)), length(dOut));
    float val = mix(fld.a, uFarVal, fade);
    float t = clamp((val - uValMin) / max(uValMax - uValMin, 1e-5), 0.0, 1.0);
    vec3 col = evalColormap(t, uColorMap);

    if (uEnableLIC != 0) {
        vec2 uvPos = vec2(vWorldPos[uUAxis], vWorldPos[uVAxis]) * uLicScale;
        vec2 v2 = vec2(fld[uUAxis], fld[uVAxis]);
        float vLen = length(v2);
        vec2 dir = (vLen > 1e-4) ? (v2 / vLen) : vec2(1.0, 0.0);
        float licAcc = 0.0;
        float wAcc = 0.0;
        for (int k = -5; k <= 5; ++k) {
            float fk = float(k);
            float w = 1.0 - abs(fk) / 6.0;
            licAcc += w * valueNoise2D(uvPos + dir * (fk * 0.42));
            wAcc += w;
        }
        float lic = licAcc / max(wAcc, 1e-4);
        col *= (0.62 + 0.76 * lic);
    }

    FragColor = vec4(col, uAlpha);
}
)GLSL";

    s_gpuSliceProg = compileProgram(kVS, kFS);
    if (s_gpuSliceProg == 0) return false;
    glGenVertexArrays(1, &s_gpuSliceVAO);
    glGenBuffers(1, &s_gpuSliceVBO);
    glGenTextures(1, &s_gpuVolTex);
    glGenTextures(1, &s_gpuSolidTex);
    return true;
}

static void renderCFDSliceGpuGL(const float* modelMat4, const float* viewMat4, const float* projMat4, float alpha) {
    if (!ensureGpuSliceResources()) return;
    const size_t total = (size_t)lbmNx * (size_t)lbmNy * (size_t)lbmNz;
    if (total == 0 || lbmUxWorld.size() != total) return;

    static auto s_lastUploadTime = std::chrono::steady_clock::now() - std::chrono::seconds(1);
    const auto nowTp = std::chrono::steady_clock::now();
    const float elapsedSinceUpload = std::chrono::duration<float>(nowTp - s_lastUploadTime).count();

    const bool dimChanged = (s_gpuVolNx != lbmNx) || (s_gpuVolNy != lbmNy) || (s_gpuVolNz != lbmNz);
    const bool modeOrModelChanged = (s_gpuVolVisMode != (int)aeroVisMode) || (s_gpuVolVertCount != modelVertexCount);
    const bool stepChanged = (s_gpuVolStep != lbmCurrentStep);
    const bool needVolUpload = dimChanged || modeOrModelChanged ||
                               (stepChanged && (elapsedSinceUpload >= 0.045f || std::abs(lbmCurrentStep - s_gpuVolStep) >= 6));
    const bool needSolidUpload = dimChanged || (s_gpuVolVertCount != modelVertexCount) || lbmIsMovingBodyActive();

    const float vinf = std::max(0.01f, flowSpeed);
    const float rho = std::max(1e-3f, airDensity);
    const float qDyn = std::max(1e-6f, 0.5f * rho * vinf * vinf);
    const float aSnd = std::max(1.0f, speedOfSound);

    if (needVolUpload) {
        static std::vector<float> rgba;
        static std::vector<unsigned char> solid;
        if (rgba.size() != total * 4u) rgba.assign(total * 4u, 0.0f);
        if (needSolidUpload && solid.size() != total) solid.assign(total, 0u);

        const int visModeInt = (int)aeroVisMode;
        const long long totalLL = (long long)total;
        const size_t uySz = lbmUyWorld.size();
        const size_t uzSz = lbmUzWorld.size();
        const size_t pSz  = lbmPressure.size();
        const size_t vSz  = lbmVorticityMag.size();
        const size_t qSz  = lbmQCriterion.size();
        const size_t tSz  = lbmTKEField.size();
        const size_t sSz  = lbmIsSolid.size();
        const float invQDyn = 1.0f / qDyn;
        const float invASnd = 1.0f / aSnd;
        const float inv2Dx = 0.5f / std::max(1e-6f, lbmCellSizeX);
        const float inv2Dy = 0.5f / std::max(1e-6f, lbmCellSizeY);
        const float inv2Dz = 0.5f / std::max(1e-6f, lbmCellSizeZ);
        const size_t sy = (size_t)lbmNx;
        const size_t sz = (size_t)lbmNx * (size_t)lbmNy;

        #ifdef _OPENMP
        #pragma omp parallel for schedule(static) if(totalLL >= 16384)
        #endif
        for (long long ii = 0; ii < totalLL; ++ii) {
            const size_t i = (size_t)ii;
            const float vx = std::isfinite(lbmUxWorld[i]) ? lbmUxWorld[i] : 0.0f;
            const float vy = (i < uySz && std::isfinite(lbmUyWorld[i])) ? lbmUyWorld[i] : 0.0f;
            const float vz = (i < uzSz && std::isfinite(lbmUzWorld[i])) ? lbmUzWorld[i] : 0.0f;
            const float spd = std::sqrt(vx*vx + vy*vy + vz*vz);
            float sc = spd;
            switch (visModeInt) {
                case (int)AeroVisMode::Pressure:
                    sc = (i < pSz && std::isfinite(lbmPressure[i])) ? (lbmPressure[i] * invQDyn) : 0.0f;
                    break;
                case (int)AeroVisMode::Vorticity:
                    sc = (i < vSz && std::isfinite(lbmVorticityMag[i])) ? lbmVorticityMag[i] : 0.0f;
                    break;
                case (int)AeroVisMode::QCriterion:
                    sc = (i < qSz && std::isfinite(lbmQCriterion[i])) ? lbmQCriterion[i] : 0.0f;
                    break;
                case (int)AeroVisMode::TurbulentKE:
                    sc = (i < tSz && std::isfinite(lbmTKEField[i])) ? lbmTKEField[i] : 0.0f;
                    break;
                case (int)AeroVisMode::MachNumber:
                    sc = spd * invASnd;
                    break;
                case (int)AeroVisMode::Helicity: {
                    const int x = (int)(i % (size_t)lbmNx);
                    const int y = (int)((i / (size_t)lbmNx) % (size_t)lbmNy);
                    const int z = (int)(i / sz);
                    if (x > 0 && x < lbmNx - 1 && y > 0 && y < lbmNy - 1 && z > 0 && z < lbmNz - 1 &&
                        uySz == total && uzSz == total) {
                        const float dux_dy = (lbmUxWorld[i + sy] - lbmUxWorld[i - sy]) * inv2Dy;
                        const float dux_dz = (lbmUxWorld[i + sz] - lbmUxWorld[i - sz]) * inv2Dz;
                        const float duy_dx = (lbmUyWorld[i + 1]  - lbmUyWorld[i - 1])  * inv2Dx;
                        const float duy_dz = (lbmUyWorld[i + sz] - lbmUyWorld[i - sz]) * inv2Dz;
                        const float duz_dx = (lbmUzWorld[i + 1]  - lbmUzWorld[i - 1])  * inv2Dx;
                        const float duz_dy = (lbmUzWorld[i + sy] - lbmUzWorld[i - sy]) * inv2Dy;
                        const float wx = duz_dy - duy_dz, wy = dux_dz - duz_dx, wz = duy_dx - dux_dy;
                        sc = vx * wx + vy * wy + vz * wz;
                    } else {
                        sc = 0.0f;
                    }
                    break;
                }
                case (int)AeroVisMode::TotalPressure: {
                    const float p = (i < pSz && std::isfinite(lbmPressure[i])) ? lbmPressure[i] : 0.0f;
                    sc = (p + 0.5f * rho * spd * spd) * invQDyn;
                    break;
                }
                default:
                    sc = spd;
                    break;
            }
            rgba[i*4u + 0u] = vx;
            rgba[i*4u + 1u] = vy;
            rgba[i*4u + 2u] = vz;
            rgba[i*4u + 3u] = sc;
            if (needSolidUpload) {
                solid[i] = (i < sSz && lbmIsSolid[i]) ? 255u : 0u;
            }
        }

        glBindTexture(GL_TEXTURE_3D, s_gpuVolTex);
        glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
        if (dimChanged) {
            glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
            glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
            glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
            glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
            glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_WRAP_R, GL_CLAMP_TO_EDGE);
            glTexImage3D(GL_TEXTURE_3D, 0, GL_RGBA32F, lbmNx, lbmNy, lbmNz, 0, GL_RGBA, GL_FLOAT, rgba.data());
        } else {
            glTexSubImage3D(GL_TEXTURE_3D, 0, 0, 0, 0, lbmNx, lbmNy, lbmNz, GL_RGBA, GL_FLOAT, rgba.data());
        }

        if (needSolidUpload) {
            glBindTexture(GL_TEXTURE_3D, s_gpuSolidTex);
            glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
            if (dimChanged) {
                glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
                glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
                glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
                glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
                glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_WRAP_R, GL_CLAMP_TO_EDGE);
                glTexImage3D(GL_TEXTURE_3D, 0, GL_R8, lbmNx, lbmNy, lbmNz, 0, GL_RED, GL_UNSIGNED_BYTE, solid.data());
            } else {
                glTexSubImage3D(GL_TEXTURE_3D, 0, 0, 0, 0, lbmNx, lbmNy, lbmNz, GL_RED, GL_UNSIGNED_BYTE, solid.data());
            }
        }
        glBindTexture(GL_TEXTURE_3D, 0);

        s_gpuVolNx = lbmNx; s_gpuVolNy = lbmNy; s_gpuVolNz = lbmNz;
        s_gpuVolStep = lbmCurrentStep;
        s_gpuVolVisMode = (int)aeroVisMode;
        s_gpuVolVertCount = modelVertexCount;
        s_lastUploadTime = nowTp;
    }

    glm::vec3 pSlice(0.0f);
    int uAxis = 0, vAxis = 2;
    float uMin = -1.0f, uMax = 1.0f, vMin = -1.0f, vMax = 1.0f;
    computeSliceBounds(aeroSliceAxis, aeroSlicePos, pSlice, uAxis, vAxis, uMin, uMax, vMin, vMax);
    glm::vec3 c[4] = { pSlice, pSlice, pSlice, pSlice };
    c[0][uAxis] = uMin; c[0][vAxis] = vMin;
    c[1][uAxis] = uMax; c[1][vAxis] = vMin;
    c[2][uAxis] = uMax; c[2][vAxis] = vMax;
    c[3][uAxis] = uMin; c[3][vAxis] = vMax;
    const float quad[18] = {
        c[0].x, c[0].y, c[0].z,  c[1].x, c[1].y, c[1].z,  c[2].x, c[2].y, c[2].z,
        c[0].x, c[0].y, c[0].z,  c[2].x, c[2].y, c[2].z,  c[3].x, c[3].y, c[3].z
    };

    float valMin = 0.0f, valMax = vinf * 1.65f, farVal = vinf;
    switch (aeroVisMode) {
        case AeroVisMode::Pressure:
            valMin = g_cpLo; valMax = std::max(g_cpLo + 0.05f, g_cpHi); farVal = 0.0f; break;
        case AeroVisMode::Vorticity:
            valMin = 0.0f; valMax = std::max(1.0f, vinf * 12.0f); farVal = 0.0f; break;
        case AeroVisMode::QCriterion:
            valMin = 0.0f; valMax = std::max(1.0f, vinf * vinf * 25.0f); farVal = 0.0f; break;
        case AeroVisMode::TurbulentKE:
            valMin = 0.0f; valMax = std::max(0.1f, 0.25f * vinf * vinf); farVal = 0.0f; break;
        case AeroVisMode::MachNumber:
            valMin = 0.0f; valMax = std::max(0.05f, (vinf * 1.65f) / aSnd); farVal = vinf / aSnd; break;
        case AeroVisMode::Helicity:
            valMin = -vinf * vinf * 5.0f; valMax = vinf * vinf * 5.0f; farVal = 0.0f; break;
        case AeroVisMode::TotalPressure:
            valMin = 0.0f; valMax = 1.6f; farVal = 1.0f; break;
        default:
            aeroEffectiveSpeedRange(valMin, valMax);
            farVal = vinf;
            break;
    }

    const float spanU = std::max(1e-3f, uMax - uMin);
    const float spanV = std::max(1e-3f, vMax - vMin);
    const float licScale = 48.0f / std::max(spanU, spanV);

    struct GpuSliceUniforms {
        unsigned int prog = 0;
        int model = -1, view = -1, proj = -1, dMin = -1, dMax = -1;
        int cmap = -1, vMin = -1, vMax = -1, alpha = -1, lic = -1;
        int uAx = -1, vAx = -1, licSc = -1, farV = -1, volTex = -1, solidTex = -1;
    };
    static GpuSliceUniforms uLoc;
    if (uLoc.prog != s_gpuSliceProg) {
        uLoc.prog = s_gpuSliceProg;
        uLoc.model = glGetUniformLocation(s_gpuSliceProg, "model");
        uLoc.view = glGetUniformLocation(s_gpuSliceProg, "view");
        uLoc.proj = glGetUniformLocation(s_gpuSliceProg, "projection");
        uLoc.dMin = glGetUniformLocation(s_gpuSliceProg, "uDomainMin");
        uLoc.dMax = glGetUniformLocation(s_gpuSliceProg, "uDomainMax");
        uLoc.cmap = glGetUniformLocation(s_gpuSliceProg, "uColorMap");
        uLoc.vMin = glGetUniformLocation(s_gpuSliceProg, "uValMin");
        uLoc.vMax = glGetUniformLocation(s_gpuSliceProg, "uValMax");
        uLoc.alpha = glGetUniformLocation(s_gpuSliceProg, "uAlpha");
        uLoc.lic = glGetUniformLocation(s_gpuSliceProg, "uEnableLIC");
        uLoc.uAx = glGetUniformLocation(s_gpuSliceProg, "uUAxis");
        uLoc.vAx = glGetUniformLocation(s_gpuSliceProg, "uVAxis");
        uLoc.licSc = glGetUniformLocation(s_gpuSliceProg, "uLicScale");
        uLoc.farV = glGetUniformLocation(s_gpuSliceProg, "uFarVal");
        uLoc.volTex = glGetUniformLocation(s_gpuSliceProg, "uVolTex");
        uLoc.solidTex = glGetUniformLocation(s_gpuSliceProg, "uSolidTex");
    }

    glDepthMask(GL_FALSE);
    glUseProgram(s_gpuSliceProg);
    glUniformMatrix4fv(uLoc.model, 1, GL_FALSE, modelMat4);
    glUniformMatrix4fv(uLoc.view, 1, GL_FALSE, viewMat4);
    glUniformMatrix4fv(uLoc.proj, 1, GL_FALSE, projMat4);
    glUniform3f(uLoc.dMin, lbmMinX, lbmMinY, lbmMinZ);
    glUniform3f(uLoc.dMax, lbmMaxX, lbmMaxY, lbmMaxZ);
    glUniform1i(uLoc.cmap, aeroColorMap);
    glUniform1f(uLoc.vMin, valMin);
    glUniform1f(uLoc.vMax, valMax);
    glUniform1f(uLoc.alpha, alpha);
    glUniform1i(uLoc.lic, aeroSliceLIC ? 1 : 0);
    glUniform1i(uLoc.uAx, uAxis);
    glUniform1i(uLoc.vAx, vAxis);
    glUniform1f(uLoc.licSc, licScale);
    glUniform1f(uLoc.farV, farVal);

    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_3D, s_gpuVolTex);
    glUniform1i(uLoc.volTex, 0);
    glActiveTexture(GL_TEXTURE1);
    glBindTexture(GL_TEXTURE_3D, s_gpuSolidTex);
    glUniform1i(uLoc.solidTex, 1);

    static float s_lastQuad[18] = {};
    static bool s_hasQuad = false;
    glBindVertexArray(s_gpuSliceVAO);
    if (!s_hasQuad || std::memcmp(s_lastQuad, quad, sizeof(quad)) != 0) {
        glBindBuffer(GL_ARRAY_BUFFER, s_gpuSliceVBO);
        glBufferData(GL_ARRAY_BUFFER, sizeof(quad), quad, GL_DYNAMIC_DRAW);
        glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, 3 * sizeof(float), (void*)0);
        glEnableVertexAttribArray(0);
        std::memcpy(s_lastQuad, quad, sizeof(quad));
        s_hasQuad = true;
    }
    glDrawArrays(GL_TRIANGLES, 0, 6);
    glBindVertexArray(0);

    glActiveTexture(GL_TEXTURE1);
    glBindTexture(GL_TEXTURE_3D, 0);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_3D, 0);
    glDepthMask(GL_TRUE);
}

void renderCFDSliceGL(unsigned int modelShaderProgram,
                      const float* modelMat4, const float* viewMat4, const float* projMat4,
                      float alpha) {
    if (modelShaderProgram == 0 || !modelMat4 || !viewMat4 || !projMat4) return;

    if (aeroSliceGpuShader && lbmParams.enabled && lbmInitialized &&
        lbmNx > 2 && lbmNy > 2 && lbmNz > 2) {
        renderCFDSliceGpuGL(modelMat4, viewMat4, projMat4, alpha);
        return;
    }

    struct SliceCacheKey {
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
    };
    static SliceCacheKey sc;
    static std::vector<float> s_pos, s_norm, s_col;

    const bool benchFreezeFlow = cameraOrbitBench().active && cameraOrbitBench().freezeFlow;
    const bool inspectFrozen = (physSimStage() == PhysSimStage::InspectReady);
    const float curFlowTime = flowParams.time;
    const bool animDirty = (!lbmParams.enabled && !benchFreezeFlow && !inspectFrozen &&
                            wakeStrength > 0.001f && timeScale > 1e-4f &&
                            std::fabs(curFlowTime - sc.flowTime) >= 0.08f);

    const bool dirty = (sc.axis != aeroSliceAxis) ||
                       (std::fabs(sc.pos - aeroSlicePos) > 1e-4f) ||
                       (std::fabs(sc.sizeScale - aeroSliceSizeScale) > 1e-4f) ||
                       (std::fabs(sc.extendBehind - aeroSliceExtendBehind) > 1e-4f) ||
                       (std::fabs(sc.offU - aeroSliceOffsetU) > 1e-4f) ||
                       (std::fabs(sc.offV - aeroSliceOffsetV) > 1e-4f) ||
                       (sc.res != aeroSliceResolution) ||
                       (sc.autoRange != aeroSliceAutoRange) ||
                       (std::fabs(sc.vMin - aeroSliceVMin) > 1e-4f) ||
                       (std::fabs(sc.vMax - aeroSliceVMax) > 1e-4f) ||
                       (sc.visMode != (int)aeroVisMode) ||
                       (sc.colorMap != aeroColorMap) ||
                       (sc.lbmOn != lbmParams.enabled) ||
                       (sc.lbmInit != lbmInitialized) ||
                       (lbmInitialized && sc.lbmStep != lbmCurrentStep) ||
                       (std::fabs(sc.speed - flowSpeed) > 1e-4f) ||
                       (std::fabs(sc.az - flowAzimuth) > 1e-3f) ||
                       (std::fabs(sc.el - flowElevation) > 1e-3f) ||
                       (sc.vertCount != modelVertexCount) ||
                       (sc.groundEn != aeroGroundEffect) ||
                       (std::fabs(sc.groundH - aeroGroundHeight) > 1e-4f) ||
                       animDirty ||
                       s_pos.empty();

    if (dirty) {
        buildCFDSliceMesh(aeroSliceAxis, aeroSlicePos, aeroSliceResolution, s_pos, s_norm, s_col);
        s_sliceMeshVertCount = (int)(s_pos.size() / 3);
        sc.axis = aeroSliceAxis;
        sc.pos = aeroSlicePos;
        sc.sizeScale = aeroSliceSizeScale;
        sc.extendBehind = aeroSliceExtendBehind;
        sc.offU = aeroSliceOffsetU;
        sc.offV = aeroSliceOffsetV;
        sc.res = aeroSliceResolution;
        sc.autoRange = aeroSliceAutoRange;
        sc.vMin = aeroSliceVMin;
        sc.vMax = aeroSliceVMax;
        sc.visMode = (int)aeroVisMode;
        sc.colorMap = aeroColorMap;
        sc.lbmOn = lbmParams.enabled;
        sc.lbmInit = lbmInitialized;
        sc.lbmStep = lbmInitialized ? lbmCurrentStep : -1;
        sc.speed = flowSpeed;
        sc.az = flowAzimuth;
        sc.el = flowElevation;
        sc.vertCount = modelVertexCount;
        sc.groundEn = aeroGroundEffect;
        sc.groundH = aeroGroundHeight;
        sc.flowTime = curFlowTime;

        if (s_sliceMeshVertCount > 0) {
            if (s_sliceMeshVAO == 0) glGenVertexArrays(1, &s_sliceMeshVAO);
            if (s_sliceMeshPosVBO == 0) glGenBuffers(1, &s_sliceMeshPosVBO);
            if (s_sliceMeshNormVBO == 0) glGenBuffers(1, &s_sliceMeshNormVBO);
            if (s_sliceMeshColVBO == 0) glGenBuffers(1, &s_sliceMeshColVBO);

            glBindVertexArray(s_sliceMeshVAO);
            glBindBuffer(GL_ARRAY_BUFFER, s_sliceMeshPosVBO);
            glBufferData(GL_ARRAY_BUFFER, s_pos.size() * sizeof(float), s_pos.data(), GL_DYNAMIC_DRAW);
            glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, 3 * sizeof(float), (void*)0);
            glEnableVertexAttribArray(0);

            glBindBuffer(GL_ARRAY_BUFFER, s_sliceMeshNormVBO);
            glBufferData(GL_ARRAY_BUFFER, s_norm.size() * sizeof(float), s_norm.data(), GL_DYNAMIC_DRAW);
            glVertexAttribPointer(1, 3, GL_FLOAT, GL_FALSE, 3 * sizeof(float), (void*)0);
            glEnableVertexAttribArray(1);

            glBindBuffer(GL_ARRAY_BUFFER, s_sliceMeshColVBO);
            glBufferData(GL_ARRAY_BUFFER, s_col.size() * sizeof(float), s_col.data(), GL_DYNAMIC_DRAW);
            glVertexAttribPointer(2, 3, GL_FLOAT, GL_FALSE, 3 * sizeof(float), (void*)0);
            glEnableVertexAttribArray(2);
            glBindVertexArray(0);
        }
    }

    if (s_sliceMeshVAO != 0 && s_sliceMeshVertCount > 0) {
        struct SliceMeshUniforms {
            unsigned int prog = 0;
            int model = -1, view = -1, proj = -1;
            int useLighting = -1, useVertexColor = -1, useRealistic = -1, alpha = -1;
        };
        static SliceMeshUniforms su;
        if (su.prog != modelShaderProgram) {
            su.prog = modelShaderProgram;
            su.model = glGetUniformLocation(modelShaderProgram, "model");
            su.view = glGetUniformLocation(modelShaderProgram, "view");
            su.proj = glGetUniformLocation(modelShaderProgram, "projection");
            su.useLighting = glGetUniformLocation(modelShaderProgram, "useLighting");
            su.useVertexColor = glGetUniformLocation(modelShaderProgram, "useVertexColor");
            su.useRealistic = glGetUniformLocation(modelShaderProgram, "useRealisticLighting");
            su.alpha = glGetUniformLocation(modelShaderProgram, "alpha");
        }
        glDepthMask(GL_FALSE);
        glUseProgram(modelShaderProgram);
        glUniformMatrix4fv(su.model, 1, GL_FALSE, modelMat4);
        glUniformMatrix4fv(su.view, 1, GL_FALSE, viewMat4);
        glUniformMatrix4fv(su.proj, 1, GL_FALSE, projMat4);
        glUniform1i(su.useLighting, 0);
        glUniform1i(su.useVertexColor, 1);
        glUniform1i(su.useRealistic, 0);
        glUniform1f(su.alpha, alpha);
        glBindVertexArray(s_sliceMeshVAO);
        glDrawArrays(GL_TRIANGLES, 0, s_sliceMeshVertCount);
        glBindVertexArray(0);
        glDepthMask(GL_TRUE);
    }
}

static unsigned int s_smokeVAO = 0, s_smokePosVBO = 0, s_smokeColVBO = 0;
static unsigned int s_acoustVAO = 0, s_acoustPosVBO = 0, s_acoustColVBO = 0;
static unsigned int s_vortexLineVAO = 0, s_vortexLineVBO = 0;
static unsigned int s_streakLineVAO = 0, s_streakLineVBO = 0;

void renderInterestingGL(unsigned int particleShaderProgram,
                         unsigned int lineShaderProgram,
                         const float* modelMat4, const float* viewMat4, const float* projMat4) {
    if (!modelMat4 || !viewMat4 || !projMat4) return;
    if (!aeroVolumetricEnabled && !aeroShowVortexTubes && !aeroShowStreaklines && !aeroShowAeroAcoustic)
        return;

    static std::vector<float> s_smokePos, s_smokeCol;
    static std::vector<float> s_vortexVerts, s_streakVerts;
    static std::vector<float> s_acoustPos, s_acoustCol;
    static float s_lastFlowT = -1.0f;
    static int s_lastStep = -999;
    static int s_lastFlags = -1;
    static bool s_hasBufs = false;
    const int curFlags = (aeroVolumetricEnabled ? 1 : 0) | (aeroShowVortexTubes ? 2 : 0) |
                         (aeroShowStreaklines ? 4 : 0) | (aeroShowAeroAcoustic ? 8 : 0);
    const int curStep = lbmInitialized ? lbmCurrentStep : -1;
    const bool benchFreeze = cameraOrbitBench().active && cameraOrbitBench().freezeFlow;
    const bool rebuilt = !s_hasBufs || s_lastFlags != curFlags || s_lastStep != curStep ||
                         (!benchFreeze && std::fabs(flowParams.time - s_lastFlowT) > 1e-4f);
    if (rebuilt) {
        buildInterestingRenderBuffers(s_smokePos, s_smokeCol, s_vortexVerts, s_streakVerts, s_acoustPos, s_acoustCol);
        s_lastFlowT = flowParams.time;
        s_lastStep = curStep;
        s_lastFlags = curFlags;
        s_hasBufs = true;
    }

    if (lineShaderProgram != 0) {
        struct LineUniforms {
            unsigned int prog = 0;
            int model = -1, view = -1, proj = -1, useVC = -1, alpha = -1;
        };
        static LineUniforms lu;
        if (lu.prog != lineShaderProgram) {
            lu.prog = lineShaderProgram;
            lu.model = glGetUniformLocation(lineShaderProgram, "model");
            lu.view = glGetUniformLocation(lineShaderProgram, "view");
            lu.proj = glGetUniformLocation(lineShaderProgram, "projection");
            lu.useVC = glGetUniformLocation(lineShaderProgram, "useVertexColor");
            lu.alpha = glGetUniformLocation(lineShaderProgram, "alpha");
        }
        auto drawLines = [&](unsigned int& vao, unsigned int& vbo,
                             const std::vector<float>& verts, float width, float alpha) {
            if (verts.empty()) return;
            const bool created = (vao == 0 || vbo == 0);
            if (vao == 0) glGenVertexArrays(1, &vao);
            if (vbo == 0) glGenBuffers(1, &vbo);
            glBindVertexArray(vao);
            if (created || rebuilt) {
                glBindBuffer(GL_ARRAY_BUFFER, vbo);
                glBufferData(GL_ARRAY_BUFFER, verts.size() * sizeof(float), verts.data(), GL_DYNAMIC_DRAW);
                glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, 6 * sizeof(float), (void*)0);
                glEnableVertexAttribArray(0);
                glVertexAttribPointer(1, 3, GL_FLOAT, GL_FALSE, 6 * sizeof(float), (void*)(3 * sizeof(float)));
                glEnableVertexAttribArray(1);
            }
            glUseProgram(lineShaderProgram);
            glUniformMatrix4fv(lu.model, 1, GL_FALSE, modelMat4);
            glUniformMatrix4fv(lu.view, 1, GL_FALSE, viewMat4);
            glUniformMatrix4fv(lu.proj, 1, GL_FALSE, projMat4);
            glUniform1i(lu.useVC, 1);
            glUniform1f(lu.alpha, alpha);
            glLineWidth(width);
            glDrawArrays(GL_LINES, 0, (GLsizei)(verts.size() / 6));
            glLineWidth(1.0f);
            glBindVertexArray(0);
        };
        drawLines(s_vortexLineVAO, s_vortexLineVBO, s_vortexVerts, 2.5f, glm::clamp(aeroVortexTubeOpacity, 0.1f, 1.0f));
        drawLines(s_streakLineVAO, s_streakLineVBO, s_streakVerts, 2.0f, glm::clamp(aeroStreakOpacity, 0.1f, 1.0f));
    }

    if (particleShaderProgram != 0) {
        struct PtUniforms {
            unsigned int prog = 0;
            int model = -1, view = -1, proj = -1, ptSz = -1;
        };
        static PtUniforms pu;
        if (pu.prog != particleShaderProgram) {
            pu.prog = particleShaderProgram;
            pu.model = glGetUniformLocation(particleShaderProgram, "model");
            pu.view = glGetUniformLocation(particleShaderProgram, "view");
            pu.proj = glGetUniformLocation(particleShaderProgram, "projection");
            pu.ptSz = glGetUniformLocation(particleShaderProgram, "pointSize");
        }
        auto drawPoints = [&](unsigned int& vao, unsigned int& pbo, unsigned int& cbo,
                              const std::vector<float>& pos, const std::vector<float>& col,
                              float pointSize) {
            if (pos.empty() || col.size() != pos.size()) return;
            const bool created = (vao == 0 || pbo == 0 || cbo == 0);
            if (vao == 0) glGenVertexArrays(1, &vao);
            if (pbo == 0) glGenBuffers(1, &pbo);
            if (cbo == 0) glGenBuffers(1, &cbo);
            glBindVertexArray(vao);
            if (created || rebuilt) {
                glBindBuffer(GL_ARRAY_BUFFER, pbo);
                glBufferData(GL_ARRAY_BUFFER, pos.size() * sizeof(float), pos.data(), GL_DYNAMIC_DRAW);
                glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, 3 * sizeof(float), (void*)0);
                glEnableVertexAttribArray(0);
                glBindBuffer(GL_ARRAY_BUFFER, cbo);
                glBufferData(GL_ARRAY_BUFFER, col.size() * sizeof(float), col.data(), GL_DYNAMIC_DRAW);
                glVertexAttribPointer(1, 3, GL_FLOAT, GL_FALSE, 3 * sizeof(float), (void*)0);
                glEnableVertexAttribArray(1);
            }
            glEnable(GL_PROGRAM_POINT_SIZE);
            glDepthMask(GL_FALSE);
            glUseProgram(particleShaderProgram);
            glUniformMatrix4fv(pu.model, 1, GL_FALSE, modelMat4);
            glUniformMatrix4fv(pu.view, 1, GL_FALSE, viewMat4);
            glUniformMatrix4fv(pu.proj, 1, GL_FALSE, projMat4);
            glUniform1f(pu.ptSz, pointSize);
            glDrawArrays(GL_POINTS, 0, (GLsizei)(pos.size() / 3));
            glDepthMask(GL_TRUE);
            glBindVertexArray(0);
        };
        drawPoints(s_smokeVAO, s_smokePosVBO, s_smokeColVBO, s_smokePos, s_smokeCol, 6.0f);
        drawPoints(s_acoustVAO, s_acoustPosVBO, s_acoustColVBO, s_acoustPos, s_acoustCol, 9.0f);
    }
}

static size_t s_colorVboBytes = 0;

void cleanupGLResources() {
    // v1.9.0: check if context is current before deleting
    auto safeDeleteVAO = [](unsigned int& vao) {
        if (vao != 0) {
            if (glIsVertexArray(vao)) glDeleteVertexArrays(1, &vao);
            vao = 0;
        }
    };
    auto safeDeleteBuf = [](unsigned int& buf) {
        if (buf != 0) {
            if (glIsBuffer(buf)) glDeleteBuffers(1, &buf);
            buf = 0;
        }
    };
    safeDeleteVAO(modelVAO);
    safeDeleteBuf(modelVBO_vertices);
    safeDeleteBuf(modelVBO_normals);
    safeDeleteBuf(modelVBO_colors);
    safeDeleteVAO(bboxVAO); safeDeleteBuf(bboxVBO);
    safeDeleteVAO(axesVAO); safeDeleteBuf(axesVBO);
    safeDeleteVAO(obstacleVAO); safeDeleteBuf(obstacleVBO); safeDeleteBuf(obstacleEBO);
    safeDeleteVAO(groundVAO); safeDeleteBuf(groundVBO); safeDeleteBuf(groundEBO);
    safeDeleteVAO(sliceVAO); safeDeleteBuf(sliceVBO);
    safeDeleteVAO(s_sliceMeshVAO);
    safeDeleteBuf(s_sliceMeshPosVBO);
    safeDeleteBuf(s_sliceMeshNormVBO);
    safeDeleteBuf(s_sliceMeshColVBO);
    s_sliceMeshVertCount = 0;
    safeDeleteVAO(s_smokeVAO); safeDeleteBuf(s_smokePosVBO); safeDeleteBuf(s_smokeColVBO);
    safeDeleteVAO(s_acoustVAO); safeDeleteBuf(s_acoustPosVBO); safeDeleteBuf(s_acoustColVBO);
    safeDeleteVAO(s_vortexLineVAO); safeDeleteBuf(s_vortexLineVBO);
    safeDeleteVAO(s_streakLineVAO); safeDeleteBuf(s_streakLineVBO);
    safeDeleteVAO(s_gpuSliceVAO); safeDeleteBuf(s_gpuSliceVBO);
    if (s_gpuVolTex != 0) { if (glIsTexture(s_gpuVolTex)) glDeleteTextures(1, &s_gpuVolTex); s_gpuVolTex = 0; }
    if (s_gpuSolidTex != 0) { if (glIsTexture(s_gpuSolidTex)) glDeleteTextures(1, &s_gpuSolidTex); s_gpuSolidTex = 0; }
    if (s_gpuSliceProg != 0) { if (glIsProgram(s_gpuSliceProg)) glDeleteProgram(s_gpuSliceProg); s_gpuSliceProg = 0; }
    s_gpuVolNx = s_gpuVolNy = s_gpuVolNz = 0;
    s_gpuVolStep = -999; s_gpuVolVisMode = -1; s_gpuVolVertCount = -1;
    safeDeleteVAO(gridVAO); safeDeleteBuf(gridVBO);
    safeDeleteVAO(streamlineVAO); safeDeleteBuf(streamlineVBO);
    safeDeleteVAO(liftDragVAO); safeDeleteBuf(liftDragVBO);
    obstacleIndexCount = 0;
    groundIndexCount = 0;
    streamlineVertexCount = 0;
    s_colorVboBytes = 0;
}

// =====================================================
// OpenGL renderer (обёртка над OpenGL-веткой отрисовки)
// =====================================================
bool OpenGLRenderer::init(GLFWwindow* window, const RendererConfig& cfg) {
    (void)cfg;
    win = window;
    initialized = true;
    std::cout << "[Renderer] OpenGL инициализирован — " << getAPIName() << std::endl;
    return true;
}
void OpenGLRenderer::shutdown() { initialized = false; }
bool OpenGLRenderer::beginFrame() { return true; }
void OpenGLRenderer::endFrame() { return; }
void OpenGLRenderer::resize(int w, int h) { glViewport(0, 0, w, h); }
void OpenGLRenderer::clearColor(glm::vec3 color) {
    glClearColor(color.r, color.g, color.b, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
}
void OpenGLRenderer::drawModel(const std::vector<float>& vertices, const std::vector<float>& normals,
                               const std::vector<float>& colors, const glm::mat4& mvp) {
    // Отрисовка OpenGL-ветки выполняется в main.cpp собственными шейдерами.
    (void)vertices; (void)normals; (void)colors; (void)mvp;
}
void OpenGLRenderer::drawParticles(const std::vector<float>& positions, const std::vector<float>& colors,
                                   float pointSize, int count) {
    (void)positions; (void)colors; (void)pointSize; (void)count;
}
void OpenGLRenderer::drawLines(const std::vector<float>& vertices, glm::vec3 color, float width) {
    (void)vertices; (void)color; (void)width;
}

// =====================================================
// Абстрактные выгрузки геометрии визуализации (render_backend.h)
// =====================================================

void renderUploadModelMesh(const std::vector<float>& vertices, const std::vector<float>& normals) {
    if (!glBackendActive()) return;
    if (modelVAO == 0) glGenVertexArrays(1, &modelVAO);
    if (modelVBO_vertices == 0) glGenBuffers(1, &modelVBO_vertices);
    if (modelVBO_normals == 0) glGenBuffers(1, &modelVBO_normals);
    glBindVertexArray(modelVAO);
    glBindBuffer(GL_ARRAY_BUFFER, modelVBO_vertices);
    glBufferData(GL_ARRAY_BUFFER, vertices.size() * sizeof(float),
                 vertices.empty() ? nullptr : vertices.data(), GL_STATIC_DRAW);
    glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, 3 * sizeof(float), (void*)0);
    glEnableVertexAttribArray(0);
    glBindBuffer(GL_ARRAY_BUFFER, modelVBO_normals);
    glBufferData(GL_ARRAY_BUFFER, normals.size() * sizeof(float),
                 normals.empty() ? nullptr : normals.data(), GL_STATIC_DRAW);
    glVertexAttribPointer(1, 3, GL_FLOAT, GL_FALSE, 3 * sizeof(float), (void*)0);
    glEnableVertexAttribArray(1);
    glBindVertexArray(0);
}

void renderUploadModelColors(const std::vector<float>& colors) {
    if (!glBackendActive()) return;   // Vulkan читает g_vertexColors по g_modelColorRevision
    int numVerts = (int)(g_vertices.size() / 3);
    if (numVerts == 0 || modelVAO == 0) return;
    if (colors.size() != (size_t)numVerts * 3) return;
    const size_t needBytes = colors.size() * sizeof(float);
    if (modelVBO_colors == 0) {
        glGenBuffers(1, &modelVBO_colors);
        glBindVertexArray(modelVAO);
        glBindBuffer(GL_ARRAY_BUFFER, modelVBO_colors);
        glBufferData(GL_ARRAY_BUFFER, needBytes, colors.data(), GL_DYNAMIC_DRAW);
        glVertexAttribPointer(2, 3, GL_FLOAT, GL_FALSE, 3 * sizeof(float), (void*)0);
        glEnableVertexAttribArray(2);
        glBindVertexArray(0);
        s_colorVboBytes = needBytes;
    } else if (needBytes != s_colorVboBytes) {
        glBindVertexArray(modelVAO);
        glBindBuffer(GL_ARRAY_BUFFER, modelVBO_colors);
        glBufferData(GL_ARRAY_BUFFER, needBytes, colors.data(), GL_DYNAMIC_DRAW);
        glVertexAttribPointer(2, 3, GL_FLOAT, GL_FALSE, 3 * sizeof(float), (void*)0);
        glEnableVertexAttribArray(2);
        glBindVertexArray(0);
        s_colorVboBytes = needBytes;
    } else {
        glBindBuffer(GL_ARRAY_BUFFER, modelVBO_colors);
        glBufferSubData(GL_ARRAY_BUFFER, 0, needBytes, colors.data());
    }
}

void renderUploadStreamlines(const std::vector<float>& verts) {
    if (!glBackendActive()) return;
    if (streamlineVAO == 0) glGenVertexArrays(1, &streamlineVAO);
    if (streamlineVBO == 0) glGenBuffers(1, &streamlineVBO);
    glBindVertexArray(streamlineVAO);
    glBindBuffer(GL_ARRAY_BUFFER, streamlineVBO);
    glBufferData(GL_ARRAY_BUFFER, verts.size() * sizeof(float),
                 verts.empty() ? nullptr : verts.data(), GL_DYNAMIC_DRAW);
    glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, 6 * sizeof(float), (void*)0);
    glEnableVertexAttribArray(0);
    glVertexAttribPointer(1, 3, GL_FLOAT, GL_FALSE, 6 * sizeof(float), (void*)(3 * sizeof(float)));
    glEnableVertexAttribArray(1);
    glBindVertexArray(0);
}

void renderUploadLiftDragArrows(const std::vector<float>& verts) {
    if (!glBackendActive()) return;
    if (liftDragVAO == 0) glGenVertexArrays(1, &liftDragVAO);
    if (liftDragVBO == 0) glGenBuffers(1, &liftDragVBO);
    glBindVertexArray(liftDragVAO);
    glBindBuffer(GL_ARRAY_BUFFER, liftDragVBO);
    glBufferData(GL_ARRAY_BUFFER, verts.size() * sizeof(float),
                 verts.empty() ? nullptr : verts.data(), GL_DYNAMIC_DRAW);
    glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, 3 * sizeof(float), (void*)0);
    glEnableVertexAttribArray(0);
    glBindVertexArray(0);
}

void renderRebuildSceneHelpers(float maxDim) {
    if (!glBackendActive()) return;
    createBoundingBoxVAO();
    createAxesVAO(maxDim * 0.6f);
    createGroundPlane(maxDim * 5.0f);
    createGrid(maxDim * 5.0f, 20);
}

void renderCleanupBackendResources() {
    s_colorVboBytes = 0;
    if (glBackendActive()) {
        cleanupGLResources();
    }
}

void renderViewportGradientGL(const glm::vec3& bgCol, bool isLight) {
    static unsigned int s_prog = 0;
    static unsigned int s_vao = 0;
    static int s_uTop = -1;
    static int s_uBot = -1;
    if (s_prog == 0) {
        static const char* kVs =
            "#version 330 core\n"
            "const vec2 p[3] = vec2[3](vec2(-1.0,-1.0), vec2(3.0,-1.0), vec2(-1.0,3.0));\n"
            "out float vT;\n"
            "void main(){\n"
            "  vec2 pos = p[gl_VertexID];\n"
            "  vT = clamp(pos.y * 0.5 + 0.5, 0.0, 1.0);\n"
            "  gl_Position = vec4(pos, 0.9999, 1.0);\n"
            "}\n";
        static const char* kFs =
            "#version 330 core\n"
            "in float vT;\n"
            "uniform vec3 uTop;\n"
            "uniform vec3 uBot;\n"
            "out vec4 FragColor;\n"
            "void main(){ FragColor = vec4(mix(uBot, uTop, smoothstep(0.0, 1.0, vT)), 1.0); }\n";
        s_prog = compileProgram(kVs, kFs);
        s_uTop = glGetUniformLocation(s_prog, "uTop");
        s_uBot = glGetUniformLocation(s_prog, "uBot");
        glGenVertexArrays(1, &s_vao);
    }
    if (s_prog == 0 || s_vao == 0) return;

    // SolidWorks "3 Point Faded": сверху спокойный прохладный верх, снизу светлее
    const glm::vec3 topCol = isLight
        ? glm::clamp(glm::vec3(bgCol.x * 0.88f, bgCol.y * 0.91f, bgCol.z * 0.96f), 0.0f, 1.0f)
        : glm::clamp(bgCol * 0.78f, 0.0f, 1.0f);
    const glm::vec3 botCol = isLight
        ? glm::clamp(bgCol + glm::vec3(0.11f, 0.09f, 0.05f), 0.0f, 1.0f)
        : glm::clamp(bgCol * 1.24f, 0.0f, 1.0f);

    const GLboolean depthWas = glIsEnabled(GL_DEPTH_TEST);
    const GLboolean blendWas = glIsEnabled(GL_BLEND);
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_BLEND);
    glDepthMask(GL_FALSE);
    glUseProgram(s_prog);
    glUniform3fv(s_uTop, 1, &topCol[0]);
    glUniform3fv(s_uBot, 1, &botCol[0]);
    glBindVertexArray(s_vao);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glBindVertexArray(0);
    glDepthMask(GL_TRUE);
    if (depthWas) glEnable(GL_DEPTH_TEST);
    if (blendWas) glEnable(GL_BLEND);
}

void renderMainSceneGL(unsigned int groundShaderProgram,
                       unsigned int modelShaderProgram,
                       unsigned int lineShaderProgram,
                       unsigned int particleShaderProgram,
                       const glm::mat4& model,
                       const glm::mat4& view,
                       const glm::mat4& projection,
                       const glm::vec3& cameraPos,
                       const glm::vec3& lightPos,
                       const glm::vec3& lightColor,
                       bool modelInFrustum) {
    struct GroundULocs {
        unsigned int prog = 0;
        int model = -1, view = -1, proj = -1, lightPos = -1, viewPos = -1, lightColor = -1, groundColor = -1, alpha = -1;
    };
    struct ModelULocs {
        unsigned int prog = 0;
        int model = -1, view = -1, proj = -1, lightPos = -1, viewPos = -1, lightColor = -1, objectColor = -1;
        int useLighting = -1, useVC = -1, useReal = -1, alpha = -1;
    };
    struct LineULocs {
        unsigned int prog = 0;
        int model = -1, view = -1, proj = -1, useVC = -1, alpha = -1, lineColor = -1;
    };
    static GroundULocs gu;
    static ModelULocs mu;
    static LineULocs lu;
    if (gu.prog != groundShaderProgram && groundShaderProgram != 0) {
        gu.prog = groundShaderProgram;
        gu.model = glGetUniformLocation(groundShaderProgram, "model");
        gu.view = glGetUniformLocation(groundShaderProgram, "view");
        gu.proj = glGetUniformLocation(groundShaderProgram, "projection");
        gu.lightPos = glGetUniformLocation(groundShaderProgram, "lightPos");
        gu.viewPos = glGetUniformLocation(groundShaderProgram, "viewPos");
        gu.lightColor = glGetUniformLocation(groundShaderProgram, "lightColor");
        gu.groundColor = glGetUniformLocation(groundShaderProgram, "groundColor");
        gu.alpha = glGetUniformLocation(groundShaderProgram, "alpha");
    }
    if (mu.prog != modelShaderProgram && modelShaderProgram != 0) {
        mu.prog = modelShaderProgram;
        mu.model = glGetUniformLocation(modelShaderProgram, "model");
        mu.view = glGetUniformLocation(modelShaderProgram, "view");
        mu.proj = glGetUniformLocation(modelShaderProgram, "projection");
        mu.lightPos = glGetUniformLocation(modelShaderProgram, "lightPos");
        mu.viewPos = glGetUniformLocation(modelShaderProgram, "viewPos");
        mu.lightColor = glGetUniformLocation(modelShaderProgram, "lightColor");
        mu.objectColor = glGetUniformLocation(modelShaderProgram, "objectColor");
        mu.useLighting = glGetUniformLocation(modelShaderProgram, "useLighting");
        mu.useVC = glGetUniformLocation(modelShaderProgram, "useVertexColor");
        mu.useReal = glGetUniformLocation(modelShaderProgram, "useRealisticLighting");
        mu.alpha = glGetUniformLocation(modelShaderProgram, "alpha");
    }
    if (lu.prog != lineShaderProgram && lineShaderProgram != 0) {
        lu.prog = lineShaderProgram;
        lu.model = glGetUniformLocation(lineShaderProgram, "model");
        lu.view = glGetUniformLocation(lineShaderProgram, "view");
        lu.proj = glGetUniformLocation(lineShaderProgram, "projection");
        lu.useVC = glGetUniformLocation(lineShaderProgram, "useVertexColor");
        lu.alpha = glGetUniformLocation(lineShaderProgram, "alpha");
        lu.lineColor = glGetUniformLocation(lineShaderProgram, "lineColor");
    }

    if ((showGroundPlane || aeroGroundEffect) && groundVAO != 0 && groundIndexCount > 0) {
        float groundY = g_voxMinY + aeroGroundHeight;
        if (!std::isfinite(groundY)) groundY = minBB.y - maxDim * 0.1f;
        glm::mat4 groundModel = glm::translate(glm::mat4(1.0f), glm::vec3(center.x, groundY, center.z));
        groundModel = glm::scale(groundModel, glm::vec3(maxDim * 2.5f, 1.0f, maxDim * 2.5f));
        glUseProgram(groundShaderProgram);
        glUniformMatrix4fv(gu.model, 1, GL_FALSE, glm::value_ptr(groundModel));
        glUniformMatrix4fv(gu.view, 1, GL_FALSE, glm::value_ptr(view));
        glUniformMatrix4fv(gu.proj, 1, GL_FALSE, glm::value_ptr(projection));
        glUniform3fv(gu.lightPos, 1, &lightPos[0]);
        glUniform3fv(gu.viewPos, 1, &cameraPos[0]);
        glUniform3fv(gu.lightColor, 1, &lightColor[0]);
        glUniform3fv(gu.groundColor, 1, &groundColor[0]);
        glUniform1f(gu.alpha, groundAlpha);
        glBindVertexArray(groundVAO);
        glDrawElements(GL_TRIANGLES, groundIndexCount, GL_UNSIGNED_INT, 0);
        glBindVertexArray(0);
        if (gridVAO != 0) {
            glUseProgram(lineShaderProgram);
            glUniformMatrix4fv(lu.model, 1, GL_FALSE, glm::value_ptr(groundModel));
            glUniformMatrix4fv(lu.view, 1, GL_FALSE, glm::value_ptr(view));
            glUniformMatrix4fv(lu.proj, 1, GL_FALSE, glm::value_ptr(projection));
            glUniform1i(lu.useVC, 0);
            glUniform1f(lu.alpha, 0.18f);
            glUniform3f(lu.lineColor, 0.3f, 0.3f, 0.35f);
            glBindVertexArray(gridVAO);
            glDrawArrays(GL_LINES, 0, 21 * 4);
            glBindVertexArray(0);
        }
    }
    if (showModel && modelInFrustum && modelVAO != 0 && modelVertexCount > 0) {
        glUseProgram(modelShaderProgram);
        glUniformMatrix4fv(mu.model, 1, GL_FALSE, glm::value_ptr(model));
        glUniformMatrix4fv(mu.view, 1, GL_FALSE, glm::value_ptr(view));
        glUniformMatrix4fv(mu.proj, 1, GL_FALSE, glm::value_ptr(projection));
        glUniform3fv(mu.lightPos, 1, &lightPos[0]);
        glUniform3fv(mu.viewPos, 1, &cameraPos[0]);
        glUniform3fv(mu.lightColor, 1, &lightColor[0]);
        glUniform3fv(mu.objectColor, 1, &modelColor[0]);
        glUniform1i(mu.useLighting, lightingEnabled ? 1 : 0);
        glUniform1i(mu.useVC, (showPressure || caeColorOverride) ? 1 : 0);
        glUniform1i(mu.useReal, aeroUseRealisticLighting ? 1 : 0);
        glUniform1f(mu.alpha, 1.0f);
        glBindVertexArray(modelVAO);
        glDrawArrays(GL_TRIANGLES, 0, modelVertexCount);
        glBindVertexArray(0);
    }
    if (showSlicePlane && aeroShowSlice && !g_vertices.empty()) {
        renderCFDSliceGL(modelShaderProgram,
                         glm::value_ptr(model),
                         glm::value_ptr(view),
                         glm::value_ptr(projection),
                         glm::clamp(aeroSliceAlpha, 0.1f, 1.0f));
        if (aeroSliceShowOutline) {
            createSlicePlane(aeroSliceAxis, aeroSlicePos);
            if (sliceVAO != 0) {
                glUseProgram(lineShaderProgram);
                glUniformMatrix4fv(lu.model, 1, GL_FALSE, glm::value_ptr(model));
                glUniformMatrix4fv(lu.view, 1, GL_FALSE, glm::value_ptr(view));
                glUniformMatrix4fv(lu.proj, 1, GL_FALSE, glm::value_ptr(projection));
                glUniform1i(lu.useVC, 0);
                glUniform1f(lu.alpha, 0.45f);
                glUniform3f(lu.lineColor, 0.2f, 0.8f, 1.0f);
                glLineWidth(2.0f);
                glBindVertexArray(sliceVAO);
                glDrawArrays(GL_LINE_LOOP, 0, 4);
                glBindVertexArray(0);
                glLineWidth(1.0f);
            }
        }
    }
    glUseProgram(lineShaderProgram);
    glUniformMatrix4fv(lu.model, 1, GL_FALSE, glm::value_ptr(model));
    glUniformMatrix4fv(lu.view, 1, GL_FALSE, glm::value_ptr(view));
    glUniformMatrix4fv(lu.proj, 1, GL_FALSE, glm::value_ptr(projection));
    glUniform1f(lu.alpha, 1.0f);
    glUniform1i(lu.useVC, 0);
    if (showBoundingBox && bboxVAO != 0) {
        glUniform3fv(lu.lineColor, 1, &bboxColor[0]);
        glBindVertexArray(bboxVAO);
        glDrawArrays(GL_LINES, 0, 24);
        glBindVertexArray(0);
    }
    if (showAxes && axesVAO != 0) {
        glBindVertexArray(axesVAO);
        glUniform3f(lu.lineColor, 1, 0, 0);
        glDrawArrays(GL_LINES, 0, 2);
        glUniform3f(lu.lineColor, 0, 1, 0);
        glDrawArrays(GL_LINES, 2, 2);
        glUniform3f(lu.lineColor, 0, 0, 1);
        glDrawArrays(GL_LINES, 4, 2);
        glBindVertexArray(0);
    }
    if (showStreamlines && streamlineVAO != 0 && streamlineVertexCount > 0) {
        glUseProgram(lineShaderProgram);
        glUniformMatrix4fv(lu.model, 1, GL_FALSE, glm::value_ptr(model));
        glUniformMatrix4fv(lu.view, 1, GL_FALSE, glm::value_ptr(view));
        glUniformMatrix4fv(lu.proj, 1, GL_FALSE, glm::value_ptr(projection));
        glUniform1i(lu.useVC, 1);
        glUniform1f(lu.alpha, streamlineAlpha);
        glLineWidth(streamlineWidth);
        glBindVertexArray(streamlineVAO);
        glDrawArrays(GL_LINES, 0, streamlineVertexCount);
        glBindVertexArray(0);
        glLineWidth(1.0f);
    }
    if (showObstacle && obstacleVAO != 0 && obstacleIndexCount > 0) {
        glDepthMask(GL_FALSE);
        glUseProgram(modelShaderProgram);
        glm::mat4 om = glm::translate(glm::mat4(1.0f), center) *
                       glm::scale(glm::mat4(1.0f), glm::vec3(flowParams.radiusX, flowParams.radiusY, flowParams.radiusZ));
        glUniformMatrix4fv(mu.model, 1, GL_FALSE, glm::value_ptr(om));
        glUniformMatrix4fv(mu.view, 1, GL_FALSE, glm::value_ptr(view));
        glUniformMatrix4fv(mu.proj, 1, GL_FALSE, glm::value_ptr(projection));
        glUniform3fv(mu.lightPos, 1, &lightPos[0]);
        glUniform3fv(mu.viewPos, 1, &cameraPos[0]);
        glUniform3fv(mu.lightColor, 1, &lightColor[0]);
        glUniform3fv(mu.objectColor, 1, &obstacleColor[0]);
        glUniform1i(mu.useLighting, 1);
        glUniform1i(mu.useVC, 0);
        glUniform1i(mu.useReal, 0);
        glUniform1f(mu.alpha, obstacleAlpha);
        glBindVertexArray(obstacleVAO);
        glDrawElements(GL_TRIANGLES, obstacleIndexCount, GL_UNSIGNED_INT, 0);
        glBindVertexArray(0);
        glDepthMask(GL_TRUE);
    }
    if (showLiftDrag && liftDragVAO != 0) {
        glUseProgram(lineShaderProgram);
        glUniformMatrix4fv(lu.model, 1, GL_FALSE, glm::value_ptr(model));
        glUniformMatrix4fv(lu.view, 1, GL_FALSE, glm::value_ptr(view));
        glUniformMatrix4fv(lu.proj, 1, GL_FALSE, glm::value_ptr(projection));
        glUniform1i(lu.useVC, 0);
        glUniform1f(lu.alpha, 1.0f);
        glLineWidth(3.0f);
        if (fabs(dragMagnitude) > 1e-6f) {
            glUniform3f(lu.lineColor, 1, 0.35f, 0.15f);
            glBindVertexArray(liftDragVAO);
            glDrawArrays(GL_LINES, 0, 2);
            glBindVertexArray(0);
        }
        if (fabs(liftMagnitude) > 1e-6f) {
            glUniform3f(lu.lineColor, 0.3f, 1, 0.3f);
            glBindVertexArray(liftDragVAO);
            glDrawArrays(GL_LINES, 2, 2);
            glBindVertexArray(0);
        }
        if (fabs(momentMagnitude) > 1e-9f) {
            glUniform3f(lu.lineColor, 0.8f, 0.3f, 1.0f);
            glBindVertexArray(liftDragVAO);
            glDrawArrays(GL_LINES, 4, 2);
            glBindVertexArray(0);
        }
        glLineWidth(1.0f);
    }
    {
        glm::mat4 worldIdentity(1.0f);
        renderInterestingGL(particleShaderProgram, lineShaderProgram,
                            glm::value_ptr(worldIdentity),
                            glm::value_ptr(view),
                            glm::value_ptr(projection));
    }
}
