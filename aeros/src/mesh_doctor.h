#ifndef AEROS_MESH_DOCTOR_H
#define AEROS_MESH_DOCTOR_H
// =====================================================
// Mesh Doctor — диагностика и авторемонт треугольной сетки (STL/OBJ/PLY).
// Header-only модуль без зависимостей OpenGL/ImGui.
// =====================================================

#include <glm/glm.hpp>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <map>
#include <queue>
#include <vector>

struct MeshAuditReport {
    int   triangleCount     = 0;
    int   uniqueVertexCount = 0;
    int   degenerateCount   = 0;
    int   nonFiniteCount    = 0;
    int   boundaryEdges     = 0;
    int   nonManifoldEdges  = 0;
    int   inconsistentEdges = 0;
    float surfaceArea       = 0.0f;
    float signedVolume      = 0.0f;
    glm::vec3 minBB{0.0f};
    glm::vec3 maxBB{0.0f};

    bool valid() const { return triangleCount > 0 && nonFiniteCount == 0; }
    bool isWatertight() const {
        return triangleCount > 0 && nonFiniteCount == 0 && degenerateCount == 0 &&
               boundaryEdges == 0 && nonManifoldEdges == 0 && inconsistentEdges == 0;
    }
};

namespace meshdoc_detail {

struct QVertex {
    int64_t x = 0, y = 0, z = 0;
    int origSlot = 0; // tri * 3 + k
    bool operator<(const QVertex& o) const {
        if (x != o.x) return x < o.x;
        if (y != o.y) return y < o.y;
        return z < o.z;
    }
    bool samePos(const QVertex& o) const {
        return x == o.x && y == o.y && z == o.z;
    }
};

struct HalfEdgeRec {
    int u = 0;      // min vertex id
    int v = 0;      // max vertex id
    int tri = 0;    // triangle index
    int dir = 1;    // +1 if edge goes u->v in triangle, -1 if v->u
    int a = 0;      // directed start vertex id
    int b = 0;      // directed end vertex id

    bool operator<(const HalfEdgeRec& o) const {
        if (u != o.u) return u < o.u;
        if (v != o.v) return v < o.v;
        return tri < o.tri;
    }
};

inline void weldTriangles(const std::vector<float>& vertices, float relEps,
                          std::vector<int>& outTriIdx,
                          std::vector<glm::vec3>& outUniquePos,
                          int& outNonFinite, int& outDegenerate,
                          float& outArea, float& outSignedVol,
                          glm::vec3& outMin, glm::vec3& outMax) {
    outTriIdx.clear();
    outUniquePos.clear();
    outNonFinite = 0;
    outDegenerate = 0;
    outArea = 0.0f;
    outSignedVol = 0.0f;
    outMin = glm::vec3(0.0f);
    outMax = glm::vec3(0.0f);

    const int nTris = (int)(vertices.size() / 9);
    if (nTris <= 0) return;

    glm::vec3 bMin(1e30f), bMax(-1e30f);
    bool anyFinite = false;
    for (int t = 0; t < nTris; ++t) {
        bool ok = true;
        glm::vec3 p[3];
        for (int k = 0; k < 3; ++k) {
            const size_t base = (size_t)t * 9u + (size_t)k * 3u;
            p[k] = glm::vec3(vertices[base], vertices[base + 1], vertices[base + 2]);
            if (!std::isfinite(p[k].x) || !std::isfinite(p[k].y) || !std::isfinite(p[k].z)) ok = false;
        }
        if (!ok) { ++outNonFinite; continue; }
        for (int k = 0; k < 3; ++k) {
            bMin = glm::min(bMin, p[k]);
            bMax = glm::max(bMax, p[k]);
        }
        anyFinite = true;
        const glm::vec3 cr = glm::cross(p[1] - p[0], p[2] - p[0]);
        const float area2 = glm::length(cr);
        if (!(area2 > 1e-14f) || !std::isfinite(area2)) {
            ++outDegenerate;
        } else {
            outArea += 0.5f * area2;
            outSignedVol += glm::dot(p[0], glm::cross(p[1], p[2])) / 6.0f;
        }
    }
    if (!anyFinite) return;
    outMin = bMin;
    outMax = bMax;

    const float diag = (std::max)(glm::length(bMax - bMin), 1e-4f);
    const double quant = (double)diag * (double)std::clamp(relEps, 1e-7f, 1e-3f);
    const double invQuant = 1.0 / quant;

    std::vector<QVertex> qv;
    qv.reserve((size_t)nTris * 3u);
    std::vector<bool> triValid((size_t)nTris, true);

    for (int t = 0; t < nTris; ++t) {
        bool ok = true;
        glm::vec3 p[3];
        for (int k = 0; k < 3; ++k) {
            const size_t base = (size_t)t * 9u + (size_t)k * 3u;
            p[k] = glm::vec3(vertices[base], vertices[base + 1], vertices[base + 2]);
            if (!std::isfinite(p[k].x) || !std::isfinite(p[k].y) || !std::isfinite(p[k].z)) ok = false;
        }
        if (!ok || !(glm::length(glm::cross(p[1] - p[0], p[2] - p[0])) > 1e-14f)) {
            triValid[t] = false;
            continue;
        }
        for (int k = 0; k < 3; ++k) {
            QVertex q;
            q.x = (int64_t)std::llround((double)p[k].x * invQuant);
            q.y = (int64_t)std::llround((double)p[k].y * invQuant);
            q.z = (int64_t)std::llround((double)p[k].z * invQuant);
            q.origSlot = t * 3 + k;
            qv.push_back(q);
        }
    }

    if (qv.empty()) return;
    std::sort(qv.begin(), qv.end());

    std::vector<int> slotToUnique((size_t)nTris * 3u, -1);
    for (size_t i = 0; i < qv.size();) {
        const int uid = (int)outUniquePos.size();
        glm::vec3 sumPos(0.0f);
        size_t j = i;
        while (j < qv.size() && qv[j].samePos(qv[i])) {
            const int slot = qv[j].origSlot;
            slotToUnique[slot] = uid;
            const size_t base = (size_t)slot * 3u;
            sumPos += glm::vec3(vertices[base], vertices[base + 1], vertices[base + 2]);
            ++j;
        }
        outUniquePos.push_back(sumPos / (float)(j - i));
        i = j;
    }

    outTriIdx.reserve((size_t)nTris * 3u);
    for (int t = 0; t < nTris; ++t) {
        if (!triValid[t]) continue;
        const int i0 = slotToUnique[t * 3 + 0];
        const int i1 = slotToUnique[t * 3 + 1];
        const int i2 = slotToUnique[t * 3 + 2];
        if (i0 < 0 || i1 < 0 || i2 < 0 || i0 == i1 || i1 == i2 || i2 == i0) continue;
        outTriIdx.push_back(i0);
        outTriIdx.push_back(i1);
        outTriIdx.push_back(i2);
    }
}

} // namespace meshdoc_detail

inline MeshAuditReport meshDoctorAnalyze(const std::vector<float>& vertices, float relEps = 1e-5f) {
    MeshAuditReport r;
    r.triangleCount = (int)(vertices.size() / 9);
    if (r.triangleCount <= 0) return r;

    std::vector<int> triIdx;
    std::vector<glm::vec3> uniquePos;
    meshdoc_detail::weldTriangles(vertices, relEps, triIdx, uniquePos,
                                  r.nonFiniteCount, r.degenerateCount,
                                  r.surfaceArea, r.signedVolume, r.minBB, r.maxBB);
    r.uniqueVertexCount = (int)uniquePos.size();

    const int nValid = (int)(triIdx.size() / 3);
    if (nValid <= 0) return r;

    std::vector<meshdoc_detail::HalfEdgeRec> edges;
    edges.reserve((size_t)nValid * 3u);
    for (int t = 0; t < nValid; ++t) {
        const int v[3] = { triIdx[t * 3], triIdx[t * 3 + 1], triIdx[t * 3 + 2] };
        for (int k = 0; k < 3; ++k) {
            const int a = v[k];
            const int b = v[(k + 1) % 3];
            meshdoc_detail::HalfEdgeRec e;
            e.u = (std::min)(a, b);
            e.v = (std::max)(a, b);
            e.tri = t;
            e.dir = (a < b) ? 1 : -1;
            e.a = a;
            e.b = b;
            edges.push_back(e);
        }
    }
    std::sort(edges.begin(), edges.end());

    for (size_t i = 0; i < edges.size();) {
        size_t j = i + 1;
        while (j < edges.size() && edges[j].u == edges[i].u && edges[j].v == edges[i].v) ++j;
        const size_t cnt = j - i;
        if (cnt == 1) {
            ++r.boundaryEdges;
        } else if (cnt == 2) {
            if (edges[i].dir == edges[i + 1].dir) ++r.inconsistentEdges;
        } else {
            ++r.nonManifoldEdges;
        }
        i = j;
    }
    return r;
}

// Авторемонт сетки: удаляет вырожденные треугольники, при необходимости закрывает
// открытые граничные циклы (веер из центроида), согласовывает обход рёбер и
// разворачивает компоненты так, чтобы нормали смотрели наружу (signedVolume >= 0).
inline MeshAuditReport meshDoctorRepair(std::vector<float>& vertices,
                                        std::vector<float>& normals,
                                        bool fillSimpleHoles = true,
                                        float relEps = 1e-5f) {
    int nonFin = 0, deg = 0;
    float area = 0.0f, vol = 0.0f;
    glm::vec3 bMin(0.0f), bMax(0.0f);
    std::vector<int> triIdx;
    std::vector<glm::vec3> pos;
    meshdoc_detail::weldTriangles(vertices, relEps, triIdx, pos,
                                  nonFin, deg, area, vol, bMin, bMax);

    int nTris = (int)(triIdx.size() / 3);
    if (nTris <= 0) {
        vertices.clear();
        normals.clear();
        return meshDoctorAnalyze(vertices, relEps);
    }

    auto buildEdges = [&](std::vector<meshdoc_detail::HalfEdgeRec>& outEdges) {
        outEdges.clear();
        outEdges.reserve((size_t)nTris * 3u);
        for (int t = 0; t < nTris; ++t) {
            const int v[3] = { triIdx[t * 3], triIdx[t * 3 + 1], triIdx[t * 3 + 2] };
            for (int k = 0; k < 3; ++k) {
                const int a = v[k], b = v[(k + 1) % 3];
                meshdoc_detail::HalfEdgeRec e;
                e.u = (std::min)(a, b);
                e.v = (std::max)(a, b);
                e.tri = t;
                e.dir = (a < b) ? 1 : -1;
                e.a = a;
                e.b = b;
                outEdges.push_back(e);
            }
        }
        std::sort(outEdges.begin(), outEdges.end());
    };

    // Шаг 1: согласуем обход смежных треугольников (BFS по связным компонентам).
    std::vector<meshdoc_detail::HalfEdgeRec> edges;
    buildEdges(edges);

    struct AdjLink { int nb; bool sameDir; };
    std::vector<std::vector<AdjLink>> adj((size_t)nTris);
    for (size_t i = 0; i < edges.size();) {
        size_t j = i + 1;
        while (j < edges.size() && edges[j].u == edges[i].u && edges[j].v == edges[i].v) ++j;
        if (j - i == 2) {
            const int tA = edges[i].tri;
            const int tB = edges[i + 1].tri;
            if (tA != tB) {
                const bool same = (edges[i].dir == edges[i + 1].dir);
                adj[tA].push_back({tB, same});
                adj[tB].push_back({tA, same});
            }
        }
        i = j;
    }

    std::vector<int> compId((size_t)nTris, -1);
    std::vector<bool> flipTri((size_t)nTris, false);
    int numComps = 0;
    for (int start = 0; start < nTris; ++start) {
        if (compId[start] >= 0) continue;
        std::queue<int> q;
        compId[start] = numComps;
        flipTri[start] = false;
        q.push(start);
        std::vector<int> compTris;
        while (!q.empty()) {
            const int cur = q.front();
            q.pop();
            compTris.push_back(cur);
            for (const AdjLink& lk : adj[cur]) {
                const bool wantFlip = lk.sameDir ? !flipTri[cur] : flipTri[cur];
                if (compId[lk.nb] < 0) {
                    compId[lk.nb] = numComps;
                    flipTri[lk.nb] = wantFlip;
                    q.push(lk.nb);
                }
            }
        }
        for (int t : compTris) {
            if (flipTri[t]) std::swap(triIdx[t * 3 + 1], triIdx[t * 3 + 2]);
        }
        double compVol = 0.0;
        for (int t : compTris) {
            const glm::vec3& p0 = pos[triIdx[t * 3 + 0]];
            const glm::vec3& p1 = pos[triIdx[t * 3 + 1]];
            const glm::vec3& p2 = pos[triIdx[t * 3 + 2]];
            compVol += (double)glm::dot(p0, glm::cross(p1, p2)) / 6.0;
        }
        if (compVol < 0.0) {
            for (int t : compTris) std::swap(triIdx[t * 3 + 1], triIdx[t * 3 + 2]);
        }
        ++numComps;
    }

    // Шаг 2: закрываем простые открытые петли (hole filling) после согласования.
    if (fillSimpleHoles) {
        buildEdges(edges);
        // Для граничного ребра a->b недостающий смежный треугольник должен идти b->a.
        std::map<int, std::vector<int>> nextMap;
        for (size_t i = 0; i < edges.size();) {
            size_t j = i + 1;
            while (j < edges.size() && edges[j].u == edges[i].u && edges[j].v == edges[i].v) ++j;
            if (j - i == 1) {
                nextMap[edges[i].b].push_back(edges[i].a);
            }
            i = j;
        }

        // Извлекаем простые замкнутые контуры и зашиваем их веером от центроида.
        while (!nextMap.empty()) {
            auto it = nextMap.begin();
            if (it->second.empty()) { nextMap.erase(it); continue; }
            const int startV = it->first;
            std::vector<int> loop;
            loop.push_back(startV);
            int cur = it->second.back();
            it->second.pop_back();
            if (it->second.empty()) nextMap.erase(it);

            bool closed = false;
            const int maxSteps = (int)pos.size() + 4;
            for (int step = 0; step < maxSteps; ++step) {
                if (cur == startV) { closed = true; break; }
                loop.push_back(cur);
                auto nit = nextMap.find(cur);
                if (nit == nextMap.end() || nit->second.empty()) break;
                const int nxt = nit->second.back();
                nit->second.pop_back();
                if (nit->second.empty()) nextMap.erase(nit);
                cur = nxt;
            }

            if (closed && loop.size() >= 3 && loop.size() <= 512) {
                glm::vec3 c(0.0f);
                for (int vid : loop) c += pos[vid];
                c /= (float)loop.size();
                const int centerIdx = (int)pos.size();
                pos.push_back(c);
                for (size_t k = 0; k < loop.size(); ++k) {
                    const int vA = loop[k];
                    const int vB = loop[(k + 1) % loop.size()];
                    triIdx.push_back(centerIdx);
                    triIdx.push_back(vA);
                    triIdx.push_back(vB);
                }
                nTris = (int)(triIdx.size() / 3);
            }
        }
    }

    // Шаг 3: перезаписываем vertices и normals (с финальной проверкой знака объёма).
    double totalVol = 0.0;
    for (int t = 0; t < nTris; ++t) {
        const glm::vec3& p0 = pos[triIdx[t * 3 + 0]];
        const glm::vec3& p1 = pos[triIdx[t * 3 + 1]];
        const glm::vec3& p2 = pos[triIdx[t * 3 + 2]];
        totalVol += (double)glm::dot(p0, glm::cross(p1, p2)) / 6.0;
    }
    if (totalVol < 0.0) {
        for (int t = 0; t < nTris; ++t) std::swap(triIdx[t * 3 + 1], triIdx[t * 3 + 2]);
    }

    vertices.clear();
    normals.clear();
    vertices.reserve((size_t)nTris * 9u);
    normals.reserve((size_t)nTris * 9u);
    for (int t = 0; t < nTris; ++t) {
        const glm::vec3& p0 = pos[triIdx[t * 3 + 0]];
        const glm::vec3& p1 = pos[triIdx[t * 3 + 1]];
        const glm::vec3& p2 = pos[triIdx[t * 3 + 2]];
        glm::vec3 n = glm::cross(p1 - p0, p2 - p0);
        const float len = glm::length(n);
        if (!(len > 1e-12f) || !std::isfinite(len)) continue;
        n /= len;
        vertices.push_back(p0.x); vertices.push_back(p0.y); vertices.push_back(p0.z);
        vertices.push_back(p1.x); vertices.push_back(p1.y); vertices.push_back(p1.z);
        vertices.push_back(p2.x); vertices.push_back(p2.y); vertices.push_back(p2.z);
        for (int k = 0; k < 3; ++k) {
            normals.push_back(n.x); normals.push_back(n.y); normals.push_back(n.z);
        }
    }

    return meshDoctorAnalyze(vertices, relEps);
}

#endif // AEROS_MESH_DOCTOR_H
