// Headless-проверка новых инженерных инструментов:
//   * генератор параметрических крыльев NACA 4-digit (naca_airfoil.h)
//   * диагностика и авторемонт сетки (mesh_doctor.h)
//   * 3D raycast BVH, 3D-зонд потока и 3D-рулетка (mesh_bvh.h, aero_probe.h)
//   * инженерный HTML5+SVG отчёт (html_report.h)
#include "naca_airfoil.h"
#include "mesh_doctor.h"
#include "aero_probe.h"
#include "html_report.h"
#include "flow_field.h"
#include "lbm.h"
#include "atmosphere.h"

#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

extern "C" void setVoxelData(const int*, const float*, int, int, int, float, float, float,
                             float, float, float) {}
extern "C" int cudaConsumeError(char* buf, int sz) { if (buf && sz > 0) buf[0] = 0; return 0; }
extern "C" int cudaLbmAvailable() { return 0; }
extern "C" int cudaLbmInit(const unsigned char*, const float*, const struct CudaLbmConfig*) { return 0; }
extern "C" int cudaLbmStep(int, const struct CudaLbmConfig*, float*, float*, float*, float*) { return 0; }
extern "C" void cudaLbmShutdown() {}

static int g_pass = 0;
static int g_fail = 0;

static void check(bool ok, const char* msg) {
    if (ok) {
        ++g_pass;
    } else {
        ++g_fail;
        std::fprintf(stderr, "FAIL: %s\n", msg);
    }
}

int main() {
    // 1. NACA 4-digit wing generator: watertight & positive volume
    {
        NacaWingConfig cfg;
        std::snprintf(cfg.code, sizeof(cfg.code), "2412");
        cfg.rootChord = 1.6f;
        cfg.taperRatio = 0.6f;
        cfg.span = 4.5f;
        cfg.sweepDeg = 10.0f;
        cfg.twistDeg = -2.0f;
        cfg.aoaDeg = 5.0f;
        std::vector<float> verts, norms;
        const bool ok = nacaBuildWingMesh(cfg, verts, norms);
        check(ok && verts.size() >= 9 * 200 && norms.size() == verts.size(),
              "NACA 2412 mesh generated with matching normals");

        const MeshAuditReport rep = meshDoctorAnalyze(verts);
        check(rep.valid(), "NACA 2412 mesh report valid");
        check(rep.degenerateCount == 0, "NACA 2412 has zero degenerate triangles");
        check(rep.boundaryEdges == 0, "NACA 2412 has zero open boundary edges");
        check(rep.nonManifoldEdges == 0, "NACA 2412 has zero non-manifold edges");
        check(rep.inconsistentEdges == 0, "NACA 2412 has consistent winding");
        check(rep.isWatertight(), "NACA 2412 is watertight");
        check(rep.signedVolume > 0.01f, "NACA 2412 has positive outward signed volume");
    }

    // 2. Mesh Doctor: detect defects and repair back to watertight
    {
        NacaWingConfig cfg;
        std::snprintf(cfg.code, sizeof(cfg.code), "0012");
        cfg.profilePts = 16;
        cfg.spanSlices = 4;
        std::vector<float> verts, norms;
        nacaBuildWingMesh(cfg, verts, norms);
        const int origTris = (int)(verts.size() / 9);
        check(origTris > 20, "NACA 0012 test mesh built");

        // Инвертируем обход 1 треугольника
        std::swap(verts[3], verts[6]);
        std::swap(verts[4], verts[7]);
        std::swap(verts[5], verts[8]);

        // Удаляем последний треугольник -> появляется дыра (3 граничных ребра)
        verts.resize(verts.size() - 9);
        norms.resize(norms.size() - 9);

        // Добавляем вырожденный треугольник
        for (int k = 0; k < 9; ++k) {
            verts.push_back(0.0f);
            norms.push_back(k % 3 == 1 ? 1.0f : 0.0f);
        }

        const MeshAuditReport badRep = meshDoctorAnalyze(verts);
        check(!badRep.isWatertight(), "Mesh Doctor detects broken mesh is not watertight");
        check(badRep.degenerateCount >= 1, "Mesh Doctor detects degenerate triangle");
        check(badRep.boundaryEdges >= 3, "Mesh Doctor detects open hole boundary edges");
        check(badRep.inconsistentEdges >= 1, "Mesh Doctor detects flipped triangle winding");

        const MeshAuditReport fixedRep = meshDoctorRepair(verts, norms, true);
        check(fixedRep.isWatertight(), "Mesh Doctor repairs mesh back to watertight");
        check(fixedRep.degenerateCount == 0, "Repaired mesh has zero degenerate triangles");
        check(fixedRep.boundaryEdges == 0, "Repaired mesh holes are closed");
        check(fixedRep.inconsistentEdges == 0, "Repaired mesh winding is consistent");
        check(fixedRep.signedVolume > 0.01f, "Repaired mesh normals point outward");
    }

    // 3. 3D Raycast, Screen Ray, 3D Flow Probe, Slice Raycast & 3D Ruler
    {
        NacaWingConfig cfg;
        std::snprintf(cfg.code, sizeof(cfg.code), "2412");
        cfg.rootChord = 2.0f;
        cfg.span = 4.0f;
        cfg.aoaDeg = 0.0f;
        std::vector<float> verts, norms;
        nacaBuildWingMesh(cfg, verts, norms);

        // Задаём состояние сцены для aero_probe.h
        flowSpeed = 25.0f;
        airDensity = 1.225f;
        airTemperature = 288.15f;
        speedOfSound = 340.3f;
        minBB = glm::vec3(-0.5f, -0.3f, -2.0f);
        maxBB = glm::vec3(1.5f, 0.3f, 2.0f);
        center = (minBB + maxBB) * 0.5f;
        maxDim = glm::length(maxBB - minBB);
        updateFlowParams();

        const glm::vec3 camPos(0.5f, 4.0f, 4.0f);
        const glm::vec3 target(0.5f, 0.0f, 0.0f);
        const glm::vec3 camFront = glm::normalize(target - camPos);
        const glm::vec3 camUp(0.0f, 1.0f, 0.0f);
        const float dispW = 1280.0f, dispH = 720.0f, fovDeg = 45.0f;

        float sx = 0.0f, sy = 0.0f;
        const bool projOk = aeroProjectWorldToScreen(target, dispW, dispH,
                                                     camPos, camFront, camUp, fovDeg, maxDim, sx, sy);
        check(projOk && std::fabs(sx - dispW * 0.5f) < 1.0f && std::fabs(sy - dispH * 0.5f) < 1.0f,
              "World target projects to screen center");

        glm::vec3 rOrig(0.0f), rDir(0.0f);
        const bool rayOk = aeroBuildScreenRay(sx, sy, dispW, dispH,
                                              camPos, camFront, camUp, fovDeg, maxDim, rOrig, rDir);
        check(rayOk, "Screen ray built");

        AeroSurfacePicker picker;
        const AeroProbeSample hit = aeroProbeAlongRay(picker, verts, 42u, rOrig, rDir,
                                                      false, 2, 0.5f);
        check(hit.valid && hit.hitModel && hit.triIndex >= 0, "3D Probe raycast hits NACA wing");
        check(std::isfinite(hit.speed) && hit.speed >= 0.0f && std::isfinite(hit.cp),
              "3D Probe computes finite speed and Cp");

        // Тест пересечения среза в потоке над крылом
        const AeroProbeSample sliceHit = aeroProbeAlongRay(picker, {}, 43u,
                                                           glm::vec3(0.5f, 1.5f, 3.0f),
                                                           glm::vec3(0.0f, 0.0f, -1.0f),
                                                           true, 2, 0.5f);
        check(sliceHit.valid && sliceHit.hitSlice && sliceHit.speed > 1.0f,
              "3D Probe hits active CFD slice plane with non-zero flow speed");

        // Тест 3D-рулетки
        AeroMeasureState meas;
        meas.active = true;
        meas.p0 = glm::vec3(0.0f, 0.0f, 0.0f);
        meas.hasStart = true;
        meas.p1 = glm::vec3(3.0f, 4.0f, 0.0f);
        meas.hasEnd = true;
        check(std::fabs(meas.distance() - 5.0f) < 1e-5f, "3D Ruler measures exact Euclidean distance");
    }

    // 4. HTML5+SVG Engineering Report
    {
        HtmlReportCfdSummary cfd;
        cfd.hasModel = true;
        cfd.modelName = "Wing <NACA 2412> & Test";
        cfd.vertexCount = 1200;
        cfd.boundsMin = glm::vec3(-0.5f, -0.2f, -2.0f);
        cfd.boundsMax = glm::vec3(1.5f, 0.2f, 2.0f);
        cfd.flowSpeed = 30.0f;
        cfd.reynolds = 3.2e6f;
        cfd.mach = 0.088f;
        cfd.cd = 0.031f;
        cfd.cl = 0.54f;
        cfd.clCd = 17.4f;
        cfd.lbmReady = true;
        cfd.lbmNx = 64; cfd.lbmNy = 48; cfd.lbmNz = 48;
        cfd.lbmSteps = 500;
        cfd.convergenceSeries = { 12.0f, 8.5f, 6.2f, 5.4f, 5.1f, 5.05f };

        AeroProbeSample p;
        p.valid = true; p.hitModel = true;
        p.worldPos = glm::vec3(0.25f, 0.1f, 0.0f);
        p.speed = 36.2f; p.mach = 0.106f; p.cp = -0.45f; p.pressurePa = -248.0f; p.temperatureK = 288.1f;
        cfd.probes.push_back(p);

        StudyProject st;
        st.name = "Wing Structural Check";
        st.results.valid = true;
        st.results.maxDisplacement = 0.0025;
        st.results.maxVonMises = 42.5e6;
        st.results.strainEnergy = 12.4;
        st.results.residualHistory = { 1e-1, 1e-3, 1e-5, 1e-7 };

        FemMesh mesh;
        mesh.nodeCount = 450;
        mesh.elemCount = 320;

        const std::string html = buildEngineeringHtmlReport(cfd, &st, &mesh, "1.49.0");
        check(html.find("<!DOCTYPE html>") != std::string::npos, "HTML report has DOCTYPE");
        check(html.find("<svg") != std::string::npos && html.find("<polyline") != std::string::npos,
              "HTML report contains embedded SVG convergence charts");
        check(html.find("Wing &lt;NACA 2412&gt; &amp; Test") != std::string::npos,
              "HTML report escapes special characters safely");
        check(html.find("Pinned 3D Flow Probe Points") != std::string::npos,
              "HTML report includes pinned 3D probe table");

        const std::string outPath = "/tmp/aeros-test-report.html";
        check(writeEngineeringHtmlReportFile(outPath, cfd, &st, &mesh, "1.49.0"),
              "HTML report written to disk");
        std::remove(outPath.c_str());
    }

    std::printf("[engineering_tools_headless] %d passed, %d failed\n", g_pass, g_fail);
    return (g_fail == 0) ? 0 : 1;
}
