#ifndef AEROS_PNG_WRITER_H
#define AEROS_PNG_WRITER_H
// =====================================================
// Aeros Engine v1.47.0 — Pure C++17 RGBA PNG encoder
// Zero external dependencies (valid PNG using RFC1950 zlib stored blocks).
// Header-only: safe to include from main.cpp and headless tests.
// =====================================================

#include <algorithm>
#include <cstdint>
#include <fstream>
#include <string>
#include <vector>

namespace aeros_png {

inline uint32_t crc32Update(uint32_t crc, const uint8_t* data, size_t len) {
    uint32_t c = crc ^ 0xFFFFFFFFu;
    for (size_t i = 0; i < len; ++i) {
        c ^= data[i];
        for (int b = 0; b < 8; ++b) {
            c = (c & 1u) ? ((c >> 1) ^ 0xEDB88320u) : (c >> 1);
        }
    }
    return c ^ 0xFFFFFFFFu;
}

inline void writeBE32(std::vector<uint8_t>& dst, uint32_t v) {
    dst.push_back((uint8_t)((v >> 24) & 0xFFu));
    dst.push_back((uint8_t)((v >> 16) & 0xFFu));
    dst.push_back((uint8_t)((v >> 8) & 0xFFu));
    dst.push_back((uint8_t)(v & 0xFFu));
}

inline void appendChunk(std::vector<uint8_t>& out, const char tag[4], const uint8_t* data, size_t len) {
    writeBE32(out, (uint32_t)len);
    const size_t typePos = out.size();
    out.push_back((uint8_t)tag[0]);
    out.push_back((uint8_t)tag[1]);
    out.push_back((uint8_t)tag[2]);
    out.push_back((uint8_t)tag[3]);
    if (len > 0 && data) out.insert(out.end(), data, data + len);
    const uint32_t crc = crc32Update(0u, out.data() + typePos, 4 + len);
    writeBE32(out, crc);
}

inline uint32_t adler32(const uint8_t* data, size_t len) {
    uint32_t s1 = 1u, s2 = 0u;
    constexpr uint32_t kMod = 65521u;
    for (size_t i = 0; i < len; ++i) {
        s1 = (s1 + data[i]) % kMod;
        s2 = (s2 + s1) % kMod;
    }
    return (s2 << 16) | s1;
}

// Writes an 8-bit RGBA PNG file.
// Set flipY=true when pixels come from glReadPixels (bottom-up origin).
inline bool writePNG_RGBA(const std::string& path, int w, int h, const uint8_t* rgba, bool flipY = false) {
    if (w <= 0 || h <= 0 || !rgba) return false;
    const size_t rowBytes = (size_t)w * 4u;
    const size_t rawBytes = (size_t)h * (1u + rowBytes);

    std::vector<uint8_t> raw;
    raw.reserve(rawBytes);
    for (int y = 0; y < h; ++y) {
        const int srcY = flipY ? (h - 1 - y) : y;
        raw.push_back(0u); // Filter type 0 (None)
        const uint8_t* row = rgba + (size_t)srcY * rowBytes;
        raw.insert(raw.end(), row, row + rowBytes);
    }

    // Wrap raw scanlines in RFC1950 zlib stream using uncompressed DEFLATE blocks (<= 65535 B each)
    std::vector<uint8_t> zlib;
    zlib.reserve(raw.size() + (raw.size() / 65535u + 1u) * 5u + 6u);
    zlib.push_back(0x78u); // CMF: 32K window, Deflate
    zlib.push_back(0x01u); // FLG: no dict, fastest, (0x78*256 + 0x01) % 31 == 0

    size_t offset = 0;
    while (offset < raw.size()) {
        const size_t chunk = std::min<size_t>(65535u, raw.size() - offset);
        const bool isFinal = (offset + chunk >= raw.size());
        zlib.push_back(isFinal ? 0x01u : 0x00u);
        const uint16_t len16 = (uint16_t)chunk;
        const uint16_t nlen16 = (uint16_t)~len16;
        zlib.push_back((uint8_t)(len16 & 0xFFu));
        zlib.push_back((uint8_t)((len16 >> 8) & 0xFFu));
        zlib.push_back((uint8_t)(nlen16 & 0xFFu));
        zlib.push_back((uint8_t)((nlen16 >> 8) & 0xFFu));
        zlib.insert(zlib.end(), raw.data() + offset, raw.data() + offset + chunk);
        offset += chunk;
    }
    writeBE32(zlib, adler32(raw.data(), raw.size()));

    std::vector<uint8_t> png;
    png.reserve(zlib.size() + 64u);
    static const uint8_t kSig[8] = {137, 80, 78, 71, 13, 10, 26, 10};
    png.insert(png.end(), kSig, kSig + 8);

    std::vector<uint8_t> ihdr;
    ihdr.reserve(13);
    writeBE32(ihdr, (uint32_t)w);
    writeBE32(ihdr, (uint32_t)h);
    ihdr.push_back(8u); // bit depth
    ihdr.push_back(6u); // color type 6 = RGBA
    ihdr.push_back(0u); // compression
    ihdr.push_back(0u); // filter
    ihdr.push_back(0u); // interlace
    appendChunk(png, "IHDR", ihdr.data(), ihdr.size());
    appendChunk(png, "IDAT", zlib.data(), zlib.size());
    appendChunk(png, "IEND", nullptr, 0);

    std::ofstream f(path, std::ios::binary | std::ios::trunc);
    if (!f) return false;
    f.write(reinterpret_cast<const char*>(png.data()), (std::streamsize)png.size());
    return f.good();
}

} // namespace aeros_png

#endif // AEROS_PNG_WRITER_H
