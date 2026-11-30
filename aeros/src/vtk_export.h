#ifndef AEROS_VTK_EXPORT_H
#define AEROS_VTK_EXPORT_H
// =====================================================
// Aeros Engine v1.46.0 — CFD Plot-Over-Line + VTK (.vti / .vtp) экспорт
// Header-only модуль без зависимостей OpenGL/ImGui.
// =====================================================

#include "globals.h"
#include "lbm.h"
#include "flow_field.h"
#include "atmosphere.h"

#include <glm/glm.hpp>
#include <vector>
#include <string>
#include <fstream>
#include <cstdio>
#include <cmath>
#include <algorithm>

struct CfdLineSample {
    float s = 0.0f;
    float x = 0.0f, y = 0.0f, z = 0.0f;
    float uMag = 0.0f, vx = 0.0f, vy = 0.0f, vz = 0.0f;
    float p = 0.0f;
    float vort = 0.0f;
};

inline float sampleLbmPressureWorld(const glm::vec3& pos) {
    if (!lbmInitialized || lbmNx <= 1 || lbmNy <= 1 || lbmNz <= 1 ||
        lbmPressure.size() != (size_t)lbmNx * (size_t)lbmNy * (size_t)lbmNz) {
        return 0.0f;
    }
    const float fx = (pos.x - lbmMinX) / std::max(1e-6f, lbmCellSizeX);
    const float fy = (pos.y - lbmMinY) / std::max(1e-6f, lbmCellSizeY);
    const float fz = (pos.z - lbmMinZ) / std::max(1e-6f, lbmCellSizeZ);
    const int ix = std::max(0, std::min(lbmNx - 2, (int)std::floor(fx)));
    const int iy = std::max(0, std::min(lbmNy - 2, (int)std::floor(fy)));
    const int iz = std::max(0, std::min(lbmNz - 2, (int)std::floor(fz)));
    const float tx = std::max(0.0f, std::min(1.0f, fx - (float)ix));
    const float ty = std::max(0.0f, std::min(1.0f, fy - (float)iy));
    const float tz = std::max(0.0f, std::min(1.0f, fz - (float)iz));

    double acc = 0.0, wsum = 0.0;
    for (int dz = 0; dz <= 1; ++dz) {
        const float wz = dz ? tz : (1.0f - tz);
        for (int dy = 0; dy <= 1; ++dy) {
            const float wy = dy ? ty : (1.0f - ty);
            for (int dx = 0; dx <= 1; ++dx) {
                const float wx = dx ? tx : (1.0f - tx);
                const size_t c = ((size_t)(iz + dz) * (size_t)lbmNy + (size_t)(iy + dy)) * (size_t)lbmNx + (size_t)(ix + dx);
                if (c < lbmIsSolid.size() && lbmIsSolid[c]) continue;
                const float pv = lbmPressure[c];
                if (!std::isfinite(pv)) continue;
                const float w = wx * wy * wz;
                acc += (double)w * (double)pv;
                wsum += (double)w;
            }
        }
    }
    return (wsum > 1e-6) ? (float)(acc / wsum) : 0.0f;
}

inline std::vector<CfdLineSample> sampleCfdLine(const glm::vec3& p0, const glm::vec3& p1, int count) {
    if (count < 2) count = 2;
    if (count > 2048) count = 2048;
    std::vector<CfdLineSample> out((size_t)count);
    const float totalLen = glm::length(p1 - p0);
    const float rhoAir = (std::isfinite(airDensity) && airDensity > 0.01f) ? airDensity : 1.225f;
    const float vInf = std::max(0.01f, flowSpeed);
    const float qDyn = 0.5f * rhoAir * vInf * vInf;
    if (!lbmInitialized) updateFlowParams();

    for (int i = 0; i < count; ++i) {
        const float t = (float)i / (float)(count - 1);
        const glm::vec3 pos = glm::mix(p0, p1, t);
        CfdLineSample sm;
        sm.s = t * totalLen;
        sm.x = pos.x; sm.y = pos.y; sm.z = pos.z;
        if (lbmInitialized) {
            const glm::vec3 v = getLBMVelocityWorld(pos);
            sm.vx = v.x; sm.vy = v.y; sm.vz = v.z;
            sm.uMag = glm::length(v);
            sm.p = sampleLbmPressureWorld(pos);
            sm.vort = getLBMVorticityWorld(pos);
        } else {
            const glm::vec3 v = computeVelocityFieldCPU(pos, flowParams);
            sm.vx = v.x; sm.vy = v.y; sm.vz = v.z;
            sm.uMag = glm::length(v);
            const float sr = sm.uMag / vInf;
            sm.p = qDyn * (1.0f - sr * sr);
            sm.vort = 0.0f;
        }
        out[(size_t)i] = sm;
    }
    return out;
}

inline bool exportCfdLineCSV(const std::string& path, const std::vector<CfdLineSample>& samples) {
    if (samples.empty()) return false;
    std::ofstream f(path, std::ios::trunc);
    if (!f) return false;
    f << "s_m,x_m,y_m,z_m,u_mag_ms,vx_ms,vy_ms,vz_ms,pressure_pa,vorticity_1s\n";
    for (const CfdLineSample& s : samples) {
        f << s.s << ',' << s.x << ',' << s.y << ',' << s.z << ','
          << s.uMag << ',' << s.vx << ',' << s.vy << ',' << s.vz << ','
          << s.p << ',' << s.vort << '\n';
    }
    return f.good();
}

// Экспорт объёмного поля LBM в XML VTK ImageData (.vti) для ParaView
inline bool exportLbmVti(const std::string& path) {
    if (!lbmInitialized || lbmNx <= 0 || lbmNy <= 0 || lbmNz <= 0) return false;
    const size_t total = (size_t)lbmNx * (size_t)lbmNy * (size_t)lbmNz;
    if (lbmUxWorld.size() != total || lbmPressure.size() != total) return false;
    std::ofstream f(path, std::ios::trunc);
    if (!f) return false;

    f << "<?xml version=\"1.0\"?>\n"
      << "<VTKFile type=\"ImageData\" version=\"0.1\" byte_order=\"LittleEndian\">\n"
      << "  <ImageData WholeExtent=\"0 " << (lbmNx - 1) << " 0 " << (lbmNy - 1) << " 0 " << (lbmNz - 1)
      << "\" Origin=\"" << lbmMinX << " " << lbmMinY << " " << lbmMinZ
      << "\" Spacing=\"" << lbmCellSizeX << " " << lbmCellSizeY << " " << lbmCellSizeZ << "\">\n"
      << "    <Piece Extent=\"0 " << (lbmNx - 1) << " 0 " << (lbmNy - 1) << " 0 " << (lbmNz - 1) << "\">\n"
      << "      <PointData Vectors=\"Velocity\" Scalars=\"Pressure\">\n";

    f << "        <DataArray type=\"Float32\" Name=\"Velocity\" NumberOfComponents=\"3\" format=\"ascii\">\n";
    for (size_t i = 0; i < total; ++i) {
        const float vx = std::isfinite(lbmUxWorld[i]) ? lbmUxWorld[i] : 0.0f;
        const float vy = std::isfinite(lbmUyWorld[i]) ? lbmUyWorld[i] : 0.0f;
        const float vz = std::isfinite(lbmUzWorld[i]) ? lbmUzWorld[i] : 0.0f;
        f << vx << ' ' << vy << ' ' << vz << '\n';
    }
    f << "        </DataArray>\n";

    f << "        <DataArray type=\"Float32\" Name=\"Pressure\" format=\"ascii\">\n";
    for (size_t i = 0; i < total; ++i) {
        f << (std::isfinite(lbmPressure[i]) ? lbmPressure[i] : 0.0f) << '\n';
    }
    f << "        </DataArray>\n";

    if (lbmVorticityMag.size() == total) {
        f << "        <DataArray type=\"Float32\" Name=\"Vorticity\" format=\"ascii\">\n";
        for (size_t i = 0; i < total; ++i) {
            f << (std::isfinite(lbmVorticityMag[i]) ? lbmVorticityMag[i] : 0.0f) << '\n';
        }
        f << "        </DataArray>\n";
    }

    if (lbmIsSolid.size() == total) {
        f << "        <DataArray type=\"Int32\" Name=\"SolidMask\" format=\"ascii\">\n";
        for (size_t i = 0; i < total; ++i) f << (lbmIsSolid[i] ? 1 : 0) << '\n';
        f << "        </DataArray>\n";
    }

    f << "      </PointData>\n"
      << "    </Piece>\n"
      << "  </ImageData>\n"
      << "</VTKFile>\n";
    return f.good();
}

// Экспорт поверхностной триангулированной модели в XML VTK PolyData (.vtp)
inline bool exportSurfaceVtp(const std::string& path) {
    const size_t nVerts = g_vertices.size() / 3;
    const size_t nTris = nVerts / 3;
    if (nTris == 0) return false;
    std::ofstream f(path, std::ios::trunc);
    if (!f) return false;

    f << "<?xml version=\"1.0\"?>\n"
      << "<VTKFile type=\"PolyData\" version=\"0.1\" byte_order=\"LittleEndian\">\n"
      << "  <PolyData>\n"
      << "    <Piece NumberOfPoints=\"" << nVerts << "\" NumberOfVerts=\"0\" NumberOfLines=\"0\" "
      << "NumberOfStrips=\"0\" NumberOfPolys=\"" << nTris << "\">\n"
      << "      <PointData";
    if (g_normals.size() == nVerts * 3) f << " Normals=\"Normals\"";
    if (g_vertexColors.size() == nVerts * 3) f << " Scalars=\"ColorR\"";
    f << ">\n";

    if (g_normals.size() == nVerts * 3) {
        f << "        <DataArray type=\"Float32\" Name=\"Normals\" NumberOfComponents=\"3\" format=\"ascii\">\n";
        for (size_t i = 0; i < nVerts; ++i)
            f << g_normals[i*3] << ' ' << g_normals[i*3+1] << ' ' << g_normals[i*3+2] << '\n';
        f << "        </DataArray>\n";
    }
    if (g_vertexColors.size() == nVerts * 3) {
        f << "        <DataArray type=\"Float32\" Name=\"ColorRGB\" NumberOfComponents=\"3\" format=\"ascii\">\n";
        for (size_t i = 0; i < nVerts; ++i)
            f << g_vertexColors[i*3] << ' ' << g_vertexColors[i*3+1] << ' ' << g_vertexColors[i*3+2] << '\n';
        f << "        </DataArray>\n";
    }
    f << "      </PointData>\n"
      << "      <Points>\n"
      << "        <DataArray type=\"Float32\" NumberOfComponents=\"3\" format=\"ascii\">\n";
    for (size_t i = 0; i < nVerts; ++i)
        f << g_vertices[i*3] << ' ' << g_vertices[i*3+1] << ' ' << g_vertices[i*3+2] << '\n';
    f << "        </DataArray>\n"
      << "      </Points>\n"
      << "      <Polys>\n"
      << "        <DataArray type=\"Int32\" Name=\"connectivity\" format=\"ascii\">\n";
    for (size_t t = 0; t < nTris; ++t)
        f << (t*3) << ' ' << (t*3 + 1) << ' ' << (t*3 + 2) << '\n';
    f << "        </DataArray>\n"
      << "        <DataArray type=\"Int32\" Name=\"offsets\" format=\"ascii\">\n";
    for (size_t t = 0; t < nTris; ++t) f << ((t + 1) * 3) << '\n';
    f << "        </DataArray>\n"
      << "      </Polys>\n"
      << "    </Piece>\n"
      << "  </PolyData>\n"
      << "</VTKFile>\n";
    return f.good();
}

#endif // AEROS_VTK_EXPORT_H
