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
#include <cstdint>
#include <cstring>
#include <algorithm>

namespace aeros_vtk {
inline std::string base64Encode(const uint8_t* data, size_t len) {
    static const char kTbl[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    out.reserve(((len + 2u) / 3u) * 4u);
    for (size_t i = 0; i < len; i += 3u) {
        const uint32_t b0 = data[i];
        const uint32_t b1 = (i + 1u < len) ? data[i + 1u] : 0u;
        const uint32_t b2 = (i + 2u < len) ? data[i + 2u] : 0u;
        const uint32_t tri = (b0 << 16) | (b1 << 8) | b2;
        out.push_back(kTbl[(tri >> 18) & 0x3Fu]);
        out.push_back(kTbl[(tri >> 12) & 0x3Fu]);
        out.push_back((i + 1u < len) ? kTbl[(tri >> 6) & 0x3Fu] : '=');
        out.push_back((i + 2u < len) ? kTbl[tri & 0x3Fu] : '=');
    }
    return out;
}

template <typename T>
inline std::string encodeVtkBinaryArray(const std::vector<T>& arr) {
    const uint32_t byteLen = (uint32_t)(arr.size() * sizeof(T));
    std::vector<uint8_t> buf(sizeof(uint32_t) + byteLen);
    std::memcpy(buf.data(), &byteLen, sizeof(uint32_t));
    if (byteLen > 0) std::memcpy(buf.data() + sizeof(uint32_t), arr.data(), byteLen);
    return base64Encode(buf.data(), buf.size());
}
} // namespace aeros_vtk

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

// Экспорт объёмного поля LBM в XML VTK ImageData (.vti) для ParaView (ASCII или Binary/Base64)
inline bool exportLbmVti(const std::string& path, bool binary = false) {
    if (!lbmInitialized || lbmNx <= 0 || lbmNy <= 0 || lbmNz <= 0) return false;
    const size_t total = (size_t)lbmNx * (size_t)lbmNy * (size_t)lbmNz;
    if (lbmUxWorld.size() != total || lbmPressure.size() != total) return false;
    std::ofstream f(path, std::ios::trunc);
    if (!f) return false;

    f << "<?xml version=\"1.0\"?>\n"
      << "<VTKFile type=\"ImageData\" version=\"0.1\" byte_order=\"LittleEndian\" header_type=\"UInt32\">\n"
      << "  <ImageData WholeExtent=\"0 " << (lbmNx - 1) << " 0 " << (lbmNy - 1) << " 0 " << (lbmNz - 1)
      << "\" Origin=\"" << lbmMinX << " " << lbmMinY << " " << lbmMinZ
      << "\" Spacing=\"" << lbmCellSizeX << " " << lbmCellSizeY << " " << lbmCellSizeZ << "\">\n"
      << "    <Piece Extent=\"0 " << (lbmNx - 1) << " 0 " << (lbmNy - 1) << " 0 " << (lbmNz - 1) << "\">\n"
      << "      <PointData Vectors=\"Velocity\" Scalars=\"Pressure\">\n";

    if (binary) {
        std::vector<float> vel(total * 3u);
        std::vector<float> pres(total);
        for (size_t i = 0; i < total; ++i) {
            vel[i*3u + 0u] = std::isfinite(lbmUxWorld[i]) ? lbmUxWorld[i] : 0.0f;
            vel[i*3u + 1u] = std::isfinite(lbmUyWorld[i]) ? lbmUyWorld[i] : 0.0f;
            vel[i*3u + 2u] = std::isfinite(lbmUzWorld[i]) ? lbmUzWorld[i] : 0.0f;
            pres[i] = std::isfinite(lbmPressure[i]) ? lbmPressure[i] : 0.0f;
        }
        f << "        <DataArray type=\"Float32\" Name=\"Velocity\" NumberOfComponents=\"3\" format=\"binary\">\n"
          << aeros_vtk::encodeVtkBinaryArray(vel) << "\n        </DataArray>\n"
          << "        <DataArray type=\"Float32\" Name=\"Pressure\" format=\"binary\">\n"
          << aeros_vtk::encodeVtkBinaryArray(pres) << "\n        </DataArray>\n";
        if (lbmVorticityMag.size() == total) {
            std::vector<float> vort(total);
            for (size_t i = 0; i < total; ++i)
                vort[i] = std::isfinite(lbmVorticityMag[i]) ? lbmVorticityMag[i] : 0.0f;
            f << "        <DataArray type=\"Float32\" Name=\"Vorticity\" format=\"binary\">\n"
              << aeros_vtk::encodeVtkBinaryArray(vort) << "\n        </DataArray>\n";
        }
        if (lbmIsSolid.size() == total) {
            std::vector<int32_t> mask(total);
            for (size_t i = 0; i < total; ++i) mask[i] = lbmIsSolid[i] ? 1 : 0;
            f << "        <DataArray type=\"Int32\" Name=\"SolidMask\" format=\"binary\">\n"
              << aeros_vtk::encodeVtkBinaryArray(mask) << "\n        </DataArray>\n";
        }
    } else {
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
    }

    f << "      </PointData>\n"
      << "    </Piece>\n"
      << "  </ImageData>\n"
      << "</VTKFile>\n";
    return f.good();
}

inline bool exportLbmVtiBinary(const std::string& path) { return exportLbmVti(path, true); }

// Экспорт поверхностной триангулированной модели в XML VTK PolyData (.vtp)
inline bool exportSurfaceVtp(const std::string& path, bool binary = false) {
    const size_t nVerts = g_vertices.size() / 3;
    const size_t nTris = nVerts / 3;
    if (nTris == 0) return false;
    std::ofstream f(path, std::ios::trunc);
    if (!f) return false;

    f << "<?xml version=\"1.0\"?>\n"
      << "<VTKFile type=\"PolyData\" version=\"0.1\" byte_order=\"LittleEndian\" header_type=\"UInt32\">\n"
      << "  <PolyData>\n"
      << "    <Piece NumberOfPoints=\"" << nVerts << "\" NumberOfVerts=\"0\" NumberOfLines=\"0\" "
      << "NumberOfStrips=\"0\" NumberOfPolys=\"" << nTris << "\">\n"
      << "      <PointData";
    if (g_normals.size() == nVerts * 3) f << " Normals=\"Normals\"";
    if (g_vertexColors.size() == nVerts * 3) f << " Scalars=\"ColorRGB\"";
    f << ">\n";

    if (binary) {
        if (g_normals.size() == nVerts * 3) {
            f << "        <DataArray type=\"Float32\" Name=\"Normals\" NumberOfComponents=\"3\" format=\"binary\">\n"
              << aeros_vtk::encodeVtkBinaryArray(g_normals) << "\n        </DataArray>\n";
        }
        if (g_vertexColors.size() == nVerts * 3) {
            f << "        <DataArray type=\"Float32\" Name=\"ColorRGB\" NumberOfComponents=\"3\" format=\"binary\">\n"
              << aeros_vtk::encodeVtkBinaryArray(g_vertexColors) << "\n        </DataArray>\n";
        }
        std::vector<float> pts(g_vertices.begin(), g_vertices.begin() + (ptrdiff_t)(nVerts * 3));
        std::vector<int32_t> conn(nTris * 3);
        std::vector<int32_t> offs(nTris);
        for (size_t t = 0; t < nTris; ++t) {
            conn[t*3 + 0] = (int32_t)(t*3 + 0);
            conn[t*3 + 1] = (int32_t)(t*3 + 1);
            conn[t*3 + 2] = (int32_t)(t*3 + 2);
            offs[t] = (int32_t)((t + 1) * 3);
        }
        f << "      </PointData>\n"
          << "      <Points>\n"
          << "        <DataArray type=\"Float32\" NumberOfComponents=\"3\" format=\"binary\">\n"
          << aeros_vtk::encodeVtkBinaryArray(pts) << "\n        </DataArray>\n"
          << "      </Points>\n"
          << "      <Polys>\n"
          << "        <DataArray type=\"Int32\" Name=\"connectivity\" format=\"binary\">\n"
          << aeros_vtk::encodeVtkBinaryArray(conn) << "\n        </DataArray>\n"
          << "        <DataArray type=\"Int32\" Name=\"offsets\" format=\"binary\">\n"
          << aeros_vtk::encodeVtkBinaryArray(offs) << "\n        </DataArray>\n"
          << "      </Polys>\n";
    } else {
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
          << "      </Polys>\n";
    }
    f << "    </Piece>\n"
      << "  </PolyData>\n"
      << "</VTKFile>\n";
    return f.good();
}

inline bool exportSurfaceVtpBinary(const std::string& path) { return exportSurfaceVtp(path, true); }

#endif // AEROS_VTK_EXPORT_H
