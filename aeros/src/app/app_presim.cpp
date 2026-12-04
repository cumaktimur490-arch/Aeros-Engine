#include "app/app_presim.h"

#include <glm/glm.hpp>
#include <algorithm>
#include <cmath>
#include <iostream>

#include "globals.h"
#include "stl_loader.h"
#include "voxel_grid.h"
#include "phys_sim.h"
#include "timelapse.h"
#include "debug_log.h"

int runHeadlessPresimCli(const std::string& modelPath, int steps,
                         const std::string& outDir, float speed, bool flagship) {
    if (!modelPath.empty()) {
        if (!loadSTL(modelPath, g_vertices, g_normals)) {
            std::cerr << "[PreSim] Failed to load STL: " << modelPath << std::endl;
            debugLogClose();
            return 2;
        }
    }
    if (g_vertices.empty()) {
        const int rings = 16, slices = 24;
        const float R = 0.5f;
        auto pushTri = [&](glm::vec3 a, glm::vec3 b, glm::vec3 c) {
            glm::vec3 n = glm::normalize(glm::cross(b - a, c - a));
            g_vertices.insert(g_vertices.end(), {a.x,a.y,a.z, b.x,b.y,b.z, c.x,c.y,c.z});
            g_normals.insert(g_normals.end(),   {n.x,n.y,n.z, n.x,n.y,n.z, n.x,n.y,n.z});
        };
        for (int r = 0; r < rings; ++r) {
            float th0 = (float)r / rings * 3.14159265f;
            float th1 = (float)(r + 1) / rings * 3.14159265f;
            for (int s = 0; s < slices; ++s) {
                float ph0 = (float)s / slices * 6.2831853f;
                float ph1 = (float)(s + 1) / slices * 6.2831853f;
                auto pt = [&](float th, float ph) {
                    return glm::vec3(R*sinf(th)*cosf(ph), R*cosf(th), R*sinf(th)*sinf(ph));
                };
                glm::vec3 p00 = pt(th0, ph0), p10 = pt(th1, ph0);
                glm::vec3 p11 = pt(th1, ph1), p01 = pt(th0, ph1);
                if (r > 0) pushTri(p00, p11, p10);
                if (r + 1 < rings) pushTri(p00, p01, p11);
            }
        }
    }
    glm::vec3 bmin(1e9f), bmax(-1e9f);
    for (size_t vi = 0; vi + 2 < g_vertices.size(); vi += 3) {
        glm::vec3 v(g_vertices[vi], g_vertices[vi+1], g_vertices[vi+2]);
        bmin = glm::min(bmin, v); bmax = glm::max(bmax, v);
    }
    center = (bmin + bmax) * 0.5f;
    minBB = bmin;
    maxBB = bmax;
    glm::vec3 ext = bmax - bmin;
    maxDim = std::max(0.01f, std::max(ext.x, std::max(ext.y, ext.z)));
    modelVertexCount = (int)g_vertices.size() / 3;
    ++g_modelMeshRevision;
    ++g_modelColorRevision;
    aeroRefArea = std::max(1e-4f, ext.y * ext.z);
    if (speed > 0.0f) flowSpeed = speed;

    buildVoxelGrid(g_vertices, voxelResolution);
    PhysSimConfig pcfg = physSimConfig();
    pcfg.targetSteps = steps;
    pcfg.outputDir = outDir;
    pcfg.flagshipMode = flagship;
    pcfg.autoAnalyze = true;
    pcfg.autoExport = true;
    bool ok = physSimRunBlocking(pcfg);
    const PhysBehaviorReport& rep = physSimReport();
    std::cout << "[PreSim] Done=" << (ok ? "OK" : "FAIL")
              << " regime=\"" << rep.regimeName << "\""
              << " MLUPS=" << rep.achievedMLUPS
              << " Cd=" << rep.cdMean << " Cl=" << rep.clMean
              << " St=" << rep.strouhalNumber
              << " md=" << physSimLastMdPath() << std::endl;
    physSimShutdown();
    timelapseShutdown();
    debugLogClose();
    return ok ? 0 : 1;
}
