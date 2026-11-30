#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <commdlg.h>
#endif

#include <fstream>
#include <sstream>
#include <string>
#include <cstdint>
#include <cstring>
#include <vector>
#include <iostream>
#include <algorithm>
#include <cmath>

#include <glm/glm.hpp>

#include "stl_loader.h"
#include "globals.h"
#include "version.h"
#include "proc_util.h"
#include "stl_format.h"   // v1.36.0 — определение формата по содержимому
#include "mem_budget.h"   // v1.36.0 — бюджет памяти вместо магического лимита
#include "debug_log.h"    // v1.36.0 — причины отказа пишутся в журнал   // v1.36.0 — запуск zenity/kdialog без shell

#ifndef _WIN32
#include <unistd.h>
#endif

// =====================================================
// STL loader v1.8.0 — исправлено + улучшения
// =====================================================
bool loadSTL(const std::string& filename, std::vector<float>& vertices, std::vector<float>& normals) {
    std::ifstream file(filename, std::ios::binary);
    if (!file.is_open()) {
        std::cerr << "[STL] Cannot open: " << filename << std::endl;
        return false;
    }

    // v1.36.0 — читаем файл ОДНИМ блоком, а не по три float на треугольник.
    // Раньше на 1M треугольников приходилось 4M вызовов read(): это не только
    // медленно, но и давало разное поведение на разных ФС. Буфер целиком —
    // 50 МБ на 1M треугольников, что заведомо меньше, чем сами вершины в RAM.
    file.seekg(0, std::ios::end);
    const std::streamoff fileSizeOff = file.tellg();
    if (fileSizeOff < 10 || fileSizeOff > (std::streamoff)(2ull << 30)) {
        std::cerr << "[STL] Недопустимый размер файла: " << fileSizeOff << " байт" << std::endl;
        DBG_ERROR("STL: недопустимый размер файла (%lld байт): %s",
                  (long long)fileSizeOff, filename.c_str());
        return false;
    }
    const std::size_t fileSize = (std::size_t)fileSizeOff;
    std::vector<unsigned char> data;
    try {
        data.resize(fileSize);
    } catch (const std::bad_alloc&) {
        std::cerr << "[STL] Не хватило памяти на файл " << fileSize << " байт" << std::endl;
        return false;
    }
    file.seekg(0, std::ios::beg);
    file.read(reinterpret_cast<char*>(data.data()), (std::streamsize)fileSize);
    if (!file) {
        std::cerr << "[STL] Ошибка чтения файла (прочитано " << file.gcount()
                  << " из " << fileSize << " байт)" << std::endl;
        DBG_ERROR("STL: ошибка чтения %s (прочитано %lld из %zu байт)",
                  filename.c_str(), (long long)file.gcount(), fileSize);
        return false;
    }
    file.close();

    const stlformat::Detection det = stlformat::detect(data.data(), data.size());
    std::cout << "[STL] Формат: "
              << (det.format == stlformat::Format::Binary ? "binary" :
                  det.format == stlformat::Format::Ascii  ? "ascii" : "unknown")
              << " (" << det.reason << "), размер " << fileSize << " байт" << std::endl;

    if (det.format == stlformat::Format::Binary) {
        const std::uint32_t nt = det.declaredTriangles;
        // Бюджет по памяти, а не по числу треугольников: вершины+нормали — это
        // 72 байта на треугольник (9 float × 2 массива).
        const std::uint64_t needRam = (std::uint64_t)nt * 9 * sizeof(float) * 2;
        const std::uint64_t budget = membudget::budgetBytes();
        if (needRam > budget) {
            std::cerr << "[STL] Модель требует " << membudget::formatBytes(needRam)
                      << " памяти, доступно " << membudget::formatBytes(budget) << std::endl;
            DBG_ERROR("STL: на %u треугольников нужно %s памяти, бюджет %s — модель не загружена; "
                      "уменьшите число треугольников в CAD (decimate) и повторите",
                      nt, membudget::formatBytes(needRam).c_str(),
                      membudget::formatBytes(budget).c_str());
            return false;
        }

        std::cout << "[STL] Binary STL, triangles=" << nt << " fileSize=" << fileSize;
        if (det.trailingBytes) std::cout << " (хвост " << det.trailingBytes << " байт проигнорирован)";
        std::cout << std::endl;

        vertices.reserve((std::size_t)nt * 9);
        normals.reserve((std::size_t)nt * 9);

        std::size_t off = 84;
        std::uint32_t dropped = 0;   // треугольники с NaN/Inf
        for (std::uint32_t i = 0; i < nt; ++i, off += 50) {
            float n[3];
            std::memcpy(n, data.data() + off, 12);
            if (!std::isfinite(n[0]) || !std::isfinite(n[1]) || !std::isfinite(n[2])) {
                n[0] = 0; n[1] = 0; n[2] = 1;
            }
            const float nLen = std::sqrt(n[0]*n[0] + n[1]*n[1] + n[2]*n[2]);
            if (nLen > 1e-6f) { n[0] /= nLen; n[1] /= nLen; n[2] /= nLen; }
            else { n[0] = 0; n[1] = 0; n[2] = 1; }

            float v[9];
            std::memcpy(v, data.data() + off + 12, 36);

            // v1.36.0 — NaN/Inf и «большие координаты» больше НЕ смешаны.
            // Раньше |x| > 1e6 обнулялось наравне с NaN: модель в миллиметрах с
            // габаритом в тысячи единиц расплющивалась, треугольник терял форму,
            // меш переставал быть замкнутым. Теперь брак отбрасывается целиком
            // (и считается), а масштаб — задача выбора единиц в model.cpp.
            bool bad = false;
            for (int k = 0; k < 9; ++k) {
                if (!std::isfinite(v[k])) { bad = true; break; }
            }
            if (bad) { ++dropped; continue; }

            for (int k = 0; k < 3; ++k) {
                vertices.push_back(v[k*3 + 0]);
                vertices.push_back(v[k*3 + 1]);
                vertices.push_back(v[k*3 + 2]);
                normals.push_back(n[0]);
                normals.push_back(n[1]);
                normals.push_back(n[2]);
            }
        }
        if (dropped > 0) {
            std::cerr << "[STL] Отброшено " << dropped
                      << " треугольников с NaN/Inf координатами" << std::endl;
            DBG_WARN("STL: отброшено %u треугольников с NaN/Inf (файл %s)",
                     dropped, filename.c_str());
        }
        std::cout << "[STL] Loaded binary: " << vertices.size()/9 << " triangles" << std::endl;
        return !vertices.empty();
    }

    if (det.format == stlformat::Format::Unknown) {
        std::cerr << "[STL] Формат не распознан: " << det.reason << std::endl;
        DBG_ERROR("STL: не удалось определить формат %s (%s)", filename.c_str(), det.reason);
        return false;
    }

    // ---------------- ASCII ----------------
    std::cout << "[STL] ASCII парсинг (" << det.reason << ")" << std::endl;
    std::istringstream iss(std::string(reinterpret_cast<const char*>(data.data()), data.size()));
    std::string line;
    std::vector<glm::vec3> tv;
    tv.reserve(10000);
    glm::vec3 cn(0.0f, 0.0f, 1.0f);
    std::uint32_t droppedAscii = 0;
    while (std::getline(iss, line)) {
        line.erase(line.begin(), std::find_if(line.begin(), line.end(),
                   [](unsigned char ch){ return !std::isspace(ch); }));
        if (line.empty()) continue;
        std::istringstream ls(line);
        std::string t; ls >> t;
        std::transform(t.begin(), t.end(), t.begin(),
                       [](unsigned char c){ return (char)std::tolower(c); });
        if (t == "facet") {
            std::string nk; ls >> nk;
            std::transform(nk.begin(), nk.end(), nk.begin(),
                           [](unsigned char c){ return (char)std::tolower(c); });
            if (nk == "normal") {
                ls >> cn.x >> cn.y >> cn.z;
                if (!std::isfinite(cn.x) || !std::isfinite(cn.y) || !std::isfinite(cn.z))
                    cn = glm::vec3(0, 0, 1);
                const float len = glm::length(cn);
                if (len > 1e-6f) cn /= len; else cn = glm::vec3(0, 0, 1);
            }
        } else if (t == "vertex") {
            glm::vec3 v; ls >> v.x >> v.y >> v.z;
            // Как и в бинарном пути: NaN — брак, большие координаты — норма.
            if (!std::isfinite(v.x) || !std::isfinite(v.y) || !std::isfinite(v.z)) {
                ++droppedAscii;
                continue;
            }
            tv.push_back(v);
        }
    }
    if (droppedAscii % 3 != 0) droppedAscii -= droppedAscii % 3;
    if (droppedAscii > 0) {
        std::cerr << "[STL] Пропущено " << droppedAscii << " вершин с NaN/Inf" << std::endl;
        DBG_WARN("STL ASCII: пропущено %u вершин с NaN/Inf", droppedAscii);
    }
    // Вершины шли тройками: если брак «сдвинул» тройку, отбрасываем остаток.
    const std::size_t triCount = tv.size() / 3;
    vertices.reserve(triCount * 9);
    normals.reserve(triCount * 9);
    for (std::size_t i = 0; i + 2 < tv.size(); i += 3) {
        glm::vec3 v0 = tv[i], v1 = tv[i+1], v2 = tv[i+2];
        glm::vec3 n = glm::cross(v1 - v0, v2 - v0);
        const float len = glm::length(n);
        if (len > 1e-9f) n /= len; else n = glm::vec3(0, 1, 0);
        for (int k = 0; k < 3; ++k) {
            const glm::vec3& v = tv[i + k];
            vertices.push_back(v.x); vertices.push_back(v.y); vertices.push_back(v.z);
            normals.push_back(n.x);  normals.push_back(n.y);  normals.push_back(n.z);
        }
    }
    std::cout << "[STL] Loaded ASCII: " << vertices.size()/9 << " triangles" << std::endl;
    return !vertices.empty();
}

// -----------------------------------------------------
// Проверка и ремонт нормалей треугольной сетки (v1.46.0)
// -----------------------------------------------------
int repairTriangleNormals(std::vector<float>& vertices, std::vector<float>& normals) {
    if (vertices.size() < 9) { normals.clear(); return 0; }
    const std::size_t triCount = vertices.size() / 9;
    if (normals.size() != triCount * 9) normals.assign(triCount * 9, 0.0f);
    int repaired = 0;
    for (std::size_t t = 0; t < triCount; ++t) {
        const std::size_t base = t * 9;
        glm::vec3 v0(vertices[base+0], vertices[base+1], vertices[base+2]);
        glm::vec3 v1(vertices[base+3], vertices[base+4], vertices[base+5]);
        glm::vec3 v2(vertices[base+6], vertices[base+7], vertices[base+8]);
        glm::vec3 faceN = glm::cross(v1 - v0, v2 - v0);
        const float faceLen = glm::length(faceN);
        faceN = (faceLen > 1e-12f && std::isfinite(faceLen)) ? (faceN / faceLen) : glm::vec3(0.0f, 1.0f, 0.0f);

        for (int k = 0; k < 3; ++k) {
            const std::size_t idx = base + (std::size_t)k * 3;
            float nx = normals[idx + 0], ny = normals[idx + 1], nz = normals[idx + 2];
            const float nLen = std::sqrt(nx * nx + ny * ny + nz * nz);
            if (!std::isfinite(nx) || !std::isfinite(ny) || !std::isfinite(nz) || nLen < 1e-5f) {
                normals[idx + 0] = faceN.x;
                normals[idx + 1] = faceN.y;
                normals[idx + 2] = faceN.z;
                repaired++;
            } else {
                const float inv = 1.0f / nLen;
                normals[idx + 0] *= inv;
                normals[idx + 1] *= inv;
                normals[idx + 2] *= inv;
            }
        }
    }
    return repaired;
}

// -----------------------------------------------------
// Wavefront .OBJ импортёр (v/vt/vn, отрицательные индексы, триангуляция полигонов)
// -----------------------------------------------------
bool loadOBJ(const std::string& filename, std::vector<float>& vertices, std::vector<float>& normals) {
    vertices.clear();
    normals.clear();
    std::ifstream file(filename);
    if (!file.is_open()) return false;

    std::vector<glm::vec3> posList;
    std::vector<glm::vec3> normList;
    std::string line;
    while (std::getline(file, line)) {
        if (line.empty() || line[0] == '#') continue;
        std::istringstream ss(line);
        std::string tok;
        ss >> tok;
        if (tok == "v") {
            float x = 0, y = 0, z = 0;
            if (ss >> x >> y >> z) {
                if (std::isfinite(x) && std::isfinite(y) && std::isfinite(z))
                    posList.emplace_back(x, y, z);
                else
                    posList.emplace_back(0.0f, 0.0f, 0.0f);
            }
        } else if (tok == "vn") {
            float nx = 0, ny = 0, nz = 0;
            if (ss >> nx >> ny >> nz) {
                if (std::isfinite(nx) && std::isfinite(ny) && std::isfinite(nz))
                    normList.emplace_back(nx, ny, nz);
                else
                    normList.emplace_back(0.0f, 0.0f, 0.0f);
            }
        } else if (tok == "f") {
            std::vector<int> vIdx, nIdx;
            std::string vert;
            while (ss >> vert) {
                int vi = 0, ni = 0;
                const size_t s1 = vert.find('/');
                try {
                    if (s1 == std::string::npos) {
                        vi = std::stoi(vert);
                    } else {
                        vi = std::stoi(vert.substr(0, s1));
                        const size_t s2 = vert.find('/', s1 + 1);
                        if (s2 != std::string::npos && s2 + 1 < vert.size()) {
                            ni = std::stoi(vert.substr(s2 + 1));
                        }
                    }
                } catch (...) { vi = 0; ni = 0; }
                if (vi < 0) vi = (int)posList.size() + 1 + vi;
                if (ni < 0) ni = (int)normList.size() + 1 + ni;
                if (vi >= 1 && vi <= (int)posList.size()) {
                    vIdx.push_back(vi - 1);
                    nIdx.push_back((ni >= 1 && ni <= (int)normList.size()) ? (ni - 1) : -1);
                }
            }
            if (vIdx.size() < 3) continue;
            for (size_t k = 1; k + 1 < vIdx.size(); ++k) {
                const int ids[3] = { vIdx[0], vIdx[k], vIdx[k + 1] };
                const int nids[3] = { nIdx[0], nIdx[k], nIdx[k + 1] };
                const glm::vec3& p0 = posList[(size_t)ids[0]];
                const glm::vec3& p1 = posList[(size_t)ids[1]];
                const glm::vec3& p2 = posList[(size_t)ids[2]];
                const glm::vec3 cr = glm::cross(p1 - p0, p2 - p0);
                if (glm::length(cr) <= 1e-18f) continue; // вырожденный треугольник
                for (int c = 0; c < 3; ++c) {
                    const glm::vec3& p = posList[(size_t)ids[c]];
                    vertices.push_back(p.x); vertices.push_back(p.y); vertices.push_back(p.z);
                    if (nids[c] >= 0) {
                        const glm::vec3& n = normList[(size_t)nids[c]];
                        normals.push_back(n.x); normals.push_back(n.y); normals.push_back(n.z);
                    } else {
                        normals.push_back(0.0f); normals.push_back(0.0f); normals.push_back(0.0f);
                    }
                }
            }
        }
    }
    if (vertices.empty()) return false;
    repairTriangleNormals(vertices, normals);
    return !vertices.empty();
}

// -----------------------------------------------------
// Stanford .PLY импортёр (ASCII + binary_little_endian + binary_big_endian)
// -----------------------------------------------------
bool loadPLY(const std::string& filename, std::vector<float>& vertices, std::vector<float>& normals) {
    vertices.clear();
    normals.clear();
    std::ifstream file(filename, std::ios::binary);
    if (!file.is_open()) return false;

    enum class PlyFmt { Unknown, Ascii, BinLE, BinBE };
    enum class PlyPropType { Unknown, Char, UChar, Short, UShort, Int, UInt, Float, Double };
    auto parseType = [](const std::string& t) -> PlyPropType {
        if (t == "char" || t == "int8") return PlyPropType::Char;
        if (t == "uchar" || t == "uint8") return PlyPropType::UChar;
        if (t == "short" || t == "int16") return PlyPropType::Short;
        if (t == "ushort" || t == "uint16") return PlyPropType::UShort;
        if (t == "int" || t == "int32") return PlyPropType::Int;
        if (t == "uint" || t == "uint32") return PlyPropType::UInt;
        if (t == "float" || t == "float32") return PlyPropType::Float;
        if (t == "double" || t == "float64") return PlyPropType::Double;
        return PlyPropType::Unknown;
    };
    auto typeSize = [](PlyPropType t) -> size_t {
        switch (t) {
            case PlyPropType::Char: case PlyPropType::UChar: return 1;
            case PlyPropType::Short: case PlyPropType::UShort: return 2;
            case PlyPropType::Int: case PlyPropType::UInt: case PlyPropType::Float: return 4;
            case PlyPropType::Double: return 8;
            default: return 0;
        }
    };

    PlyFmt fmt = PlyFmt::Unknown;
    size_t vCount = 0, fCount = 0;
    struct VertProp { std::string name; PlyPropType type; };
    std::vector<VertProp> vProps;
    PlyPropType faceCntType = PlyPropType::UChar, faceIdxType = PlyPropType::Int;
    int inElem = 0; // 1 = vertex, 2 = face, 3 = other

    std::string line;
    if (!std::getline(file, line)) return false;
    while (!line.empty() && line.back() == '\r') line.pop_back();
    if (line != "ply") return false;

    bool gotEndHeader = false;
    while (std::getline(file, line)) {
        while (!line.empty() && line.back() == '\r') line.pop_back();
        std::istringstream ss(line);
        std::string kw;
        ss >> kw;
        if (kw == "end_header") { gotEndHeader = true; break; }
        if (kw == "format") {
            std::string fstr; ss >> fstr;
            if (fstr == "ascii") fmt = PlyFmt::Ascii;
            else if (fstr == "binary_little_endian") fmt = PlyFmt::BinLE;
            else if (fstr == "binary_big_endian") fmt = PlyFmt::BinBE;
        } else if (kw == "element") {
            std::string el; size_t cnt = 0;
            ss >> el >> cnt;
            if (el == "vertex") { vCount = cnt; inElem = 1; }
            else if (el == "face") { fCount = cnt; inElem = 2; }
            else inElem = 3;
        } else if (kw == "property") {
            if (inElem == 1) {
                std::string t, n; ss >> t >> n;
                PlyPropType pt = parseType(t);
                if (pt == PlyPropType::Unknown) return false;
                vProps.push_back({n, pt});
            } else if (inElem == 2) {
                std::string t1; ss >> t1;
                if (t1 == "list") {
                    std::string ct, it, n; ss >> ct >> it >> n;
                    faceCntType = parseType(ct);
                    faceIdxType = parseType(it);
                }
            }
        }
    }
    if (!gotEndHeader || fmt == PlyFmt::Unknown || vCount == 0 || fCount == 0) return false;
    if (vCount > 20000000 || fCount > 40000000) return false;

    int ix = -1, iy = -1, iz = -1, inx = -1, iny = -1, inz = -1;
    for (int i = 0; i < (int)vProps.size(); ++i) {
        if (vProps[(size_t)i].name == "x") ix = i;
        else if (vProps[(size_t)i].name == "y") iy = i;
        else if (vProps[(size_t)i].name == "z") iz = i;
        else if (vProps[(size_t)i].name == "nx") inx = i;
        else if (vProps[(size_t)i].name == "ny") iny = i;
        else if (vProps[(size_t)i].name == "nz") inz = i;
    }
    if (ix < 0 || iy < 0 || iz < 0) return false;

    std::vector<glm::vec3> posList(vCount, glm::vec3(0.0f));
    std::vector<glm::vec3> normList(vCount, glm::vec3(0.0f));
    const bool hasVertNorm = (inx >= 0 && iny >= 0 && inz >= 0);

    auto addFace = [&](const std::vector<int>& ids) {
        if (ids.size() < 3) return;
        for (size_t k = 1; k + 1 < ids.size(); ++k) {
            const int tri[3] = { ids[0], ids[k], ids[k + 1] };
            const glm::vec3& p0 = posList[(size_t)tri[0]];
            const glm::vec3& p1 = posList[(size_t)tri[1]];
            const glm::vec3& p2 = posList[(size_t)tri[2]];
            if (glm::length(glm::cross(p1 - p0, p2 - p0)) <= 1e-18f) continue;
            for (int c = 0; c < 3; ++c) {
                const glm::vec3& p = posList[(size_t)tri[c]];
                vertices.push_back(p.x); vertices.push_back(p.y); vertices.push_back(p.z);
                if (hasVertNorm) {
                    const glm::vec3& n = normList[(size_t)tri[c]];
                    normals.push_back(n.x); normals.push_back(n.y); normals.push_back(n.z);
                } else {
                    normals.push_back(0.0f); normals.push_back(0.0f); normals.push_back(0.0f);
                }
            }
        }
    };

    if (fmt == PlyFmt::Ascii) {
        for (size_t v = 0; v < vCount; ++v) {
            if (!std::getline(file, line)) return false;
            std::istringstream ss(line);
            for (int p = 0; p < (int)vProps.size(); ++p) {
                double val = 0.0;
                if (!(ss >> val)) return false;
                if (!std::isfinite(val)) val = 0.0;
                if (p == ix) posList[v].x = (float)val;
                else if (p == iy) posList[v].y = (float)val;
                else if (p == iz) posList[v].z = (float)val;
                else if (p == inx) normList[v].x = (float)val;
                else if (p == iny) normList[v].y = (float)val;
                else if (p == inz) normList[v].z = (float)val;
            }
        }
        for (size_t fc = 0; fc < fCount; ++fc) {
            if (!std::getline(file, line)) break;
            std::istringstream ss(line);
            int n = 0;
            if (!(ss >> n) || n < 3 || n > 128) continue;
            std::vector<int> ids;
            ids.reserve((size_t)n);
            bool ok = true;
            for (int k = 0; k < n; ++k) {
                int idx = -1;
                if (!(ss >> idx) || idx < 0 || idx >= (int)vCount) { ok = false; break; }
                ids.push_back(idx);
            }
            if (ok) addFace(ids);
        }
    } else {
        const bool bigEndian = (fmt == PlyFmt::BinBE);
        auto readScalar = [&](PlyPropType t, double& out) -> bool {
            unsigned char buf[8];
            const size_t sz = typeSize(t);
            if (sz == 0 || !file.read(reinterpret_cast<char*>(buf), (std::streamsize)sz)) return false;
            if (bigEndian && sz > 1) std::reverse(buf, buf + sz);
            switch (t) {
                case PlyPropType::Char:   { int8_t x;   std::memcpy(&x, buf, 1); out = (double)x; break; }
                case PlyPropType::UChar:  { uint8_t x;  std::memcpy(&x, buf, 1); out = (double)x; break; }
                case PlyPropType::Short:  { int16_t x;  std::memcpy(&x, buf, 2); out = (double)x; break; }
                case PlyPropType::UShort: { uint16_t x; std::memcpy(&x, buf, 2); out = (double)x; break; }
                case PlyPropType::Int:    { int32_t x;  std::memcpy(&x, buf, 4); out = (double)x; break; }
                case PlyPropType::UInt:   { uint32_t x; std::memcpy(&x, buf, 4); out = (double)x; break; }
                case PlyPropType::Float:  { float x;    std::memcpy(&x, buf, 4); out = (double)x; break; }
                case PlyPropType::Double: { double x;   std::memcpy(&x, buf, 8); out = x; break; }
                default: return false;
            }
            if (!std::isfinite(out)) out = 0.0;
            return true;
        };
        for (size_t v = 0; v < vCount; ++v) {
            for (int p = 0; p < (int)vProps.size(); ++p) {
                double val = 0.0;
                if (!readScalar(vProps[(size_t)p].type, val)) return false;
                if (p == ix) posList[v].x = (float)val;
                else if (p == iy) posList[v].y = (float)val;
                else if (p == iz) posList[v].z = (float)val;
                else if (p == inx) normList[v].x = (float)val;
                else if (p == iny) normList[v].y = (float)val;
                else if (p == inz) normList[v].z = (float)val;
            }
        }
        for (size_t fc = 0; fc < fCount; ++fc) {
            double cntD = 0.0;
            if (!readScalar(faceCntType, cntD)) break;
            const int n = (int)cntD;
            if (n < 0 || n > 128) break;
            std::vector<int> ids;
            ids.reserve((size_t)n);
            bool ok = true;
            for (int k = 0; k < n; ++k) {
                double idxD = -1.0;
                if (!readScalar(faceIdxType, idxD)) { ok = false; break; }
                const int idx = (int)idxD;
                if (idx < 0 || idx >= (int)vCount) ok = false;
                else ids.push_back(idx);
            }
            if (ok && n >= 3) addFace(ids);
        }
    }
    if (vertices.empty()) return false;
    repairTriangleNormals(vertices, normals);
    return !vertices.empty();
}

bool loadMeshAuto(const std::string& filename, std::vector<float>& vertices, std::vector<float>& normals) {
    const size_t dot = filename.find_last_of('.');
    std::string ext = (dot == std::string::npos) ? "" : filename.substr(dot);
    for (char& ch : ext) {
        if (ch >= 'A' && ch <= 'Z') ch = (char)(ch - 'A' + 'a');
    }
    bool ok = false;
    if (ext == ".obj") ok = loadOBJ(filename, vertices, normals);
    else if (ext == ".ply") ok = loadPLY(filename, vertices, normals);
    else ok = loadSTL(filename, vertices, normals);
    if (ok) repairTriangleNormals(vertices, normals);
    return ok;
}

// =====================================================
// Запуск диалога на Linux без shell (v1.36.0).
//
// Возвращает выбранный путь или пустую строку (отмена / диалог не установлен).
// Никакой склейки командной строки: argv уходит в execvp как есть, поэтому путь
// с апострофом, кавычкой или `$(...)` — это просто имя файла, а не команда.
// =====================================================
namespace {
#ifndef _WIN32
enum class DialogStatus { NotFound, Cancelled, Ok };

DialogStatus runFileDialog(const std::vector<std::string>& argv, std::string& outPath) {
    outPath.clear();
    const procutil::Result r = procutil::runCapture(argv);
    if (!r.launched || r.exitCode == 127) return DialogStatus::NotFound;
    if (!r.ok) return DialogStatus::Cancelled;
    outPath = r.output;
    while (!outPath.empty() && (outPath.back() == '\n' || outPath.back() == '\r')) outPath.pop_back();
    return outPath.empty() ? DialogStatus::Cancelled : DialogStatus::Ok;
}
#endif
} // namespace

// =====================================================
// Диалог выбора файла v1.19.0 — Windows + Linux (zenity/kdialog/console)
// =====================================================
std::string openFileDialog(void* ownerWindow) {
#ifdef _WIN32
    OPENFILENAMEA ofn;
    char fileName[4096] = "";
    char initialDir[4096] = "";
    GetCurrentDirectoryA((DWORD)sizeof(initialDir), initialDir);
    ZeroMemory(&ofn, sizeof(ofn));
    ofn.lStructSize = sizeof(ofn);
    HWND owner = (HWND)(ownerWindow ? ownerWindow : g_mainWin32Hwnd);
    if (!owner) owner = GetActiveWindow();
    ofn.hwndOwner = owner;
    ofn.lpstrFilter = "3D Models & Study (*.stl;*.obj;*.ply;*.aerosproj)\0*.stl;*.obj;*.ply;*.aerosproj;*.study;*.aero\0Model Files (*.stl;*.obj;*.ply)\0*.stl;*.obj;*.ply\0All Files (*.*)\0*.*\0";
    ofn.lpstrFile = fileName;
    ofn.nMaxFile = (DWORD)sizeof(fileName);
    ofn.lpstrInitialDir = initialDir;
    ofn.lpstrTitle = "Select STL Model - Aeros Engine v" AEROS_VERSION_STRING;
    ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_HIDEREADONLY | OFN_NOCHANGEDIR;
    ofn.lpstrDefExt = "stl";
    if (GetOpenFileNameA(&ofn)) return std::string(fileName);
    return "";
#else
    // Linux — zenity, затем kdialog, затем известные пути.
    // v1.36.0 — без popen: команды передаются execvp() массивом аргументов,
    // оболочки в цепочке нет. Раньше строка диалога склеивалась в shell-команду.
    {
        std::string s;
        DialogStatus st = runFileDialog({
            "zenity", "--file-selection",
            "--file-filter=3D Models & Study | *.stl *.STL *.obj *.OBJ *.ply *.PLY *.aerosproj *.study *.aero",
            "--file-filter=All files | *",
            "--title=Open Model - Aeros Engine v" AEROS_VERSION_STRING}, s);
        if (st == DialogStatus::Ok) return s;
        if (st == DialogStatus::Cancelled) return "";

        st = runFileDialog({"kdialog", "--getopenfilename", ".", "*.stl *.obj *.ply *.aerosproj | 3D Models & Study Files"}, s);
        if (st == DialogStatus::Ok) return s;
        if (st == DialogStatus::Cancelled) return "";
    }
    // Fallback: check common locations
    std::vector<std::string> candidates = {
        "./models/model.stl", "./model.stl", "./bin/models/model.stl",
        "./aeros/models/model.stl", "./aeros/bin/models/sample_cube.stl",
        "/usr/share/aeros-engine/models/model.stl",
        "/usr/local/share/aeros-engine/models/model.stl",
        "./sample_cube.stl"
    };
    for (auto& c : candidates) {
        std::ifstream f(c);
        if (f.good()) {
            std::cout << "[FileDialog] Linux fallback using: " << c << std::endl;
            return c;
        }
    }
    // Если программа запущена не из интерактивного терминала (GUI/ярлык),
    // чтение std::cin заблокирует поток UI навсегда («программа зависает»).
    if (!isatty(STDIN_FILENO)) {
        DBG_WARN("диалог выбора файла недоступен (нет zenity/kdialog и интерактивного терминала)");
        return "";
    }
    std::cout << "Enter STL file path (or drag & drop): ";
    std::string input;
    if (!std::getline(std::cin, input)) return "";
    // Remove quotes if present
    if (input.size() >= 2 && input.front() == '\'' && input.back() == '\'') input = input.substr(1, input.size()-2);
    if (input.size() >= 2 && input.front() == '"' && input.back() == '"') input = input.substr(1, input.size()-2);
    return input;
#endif
}
