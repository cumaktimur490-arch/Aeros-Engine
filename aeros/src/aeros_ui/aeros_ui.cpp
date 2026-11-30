// ============================================================================
// AerosUI — standalone C++17 immediate-mode CAD/CAE UI engine implementation
// Zero Dear ImGui dependency.
// ============================================================================

#include "aeros_ui.h"
#include "../ui_png_icons.h"

#define STB_RECT_PACK_IMPLEMENTATION
#include "../../../libs/stb/stb_rectpack.h"

#define STB_TRUETYPE_IMPLEMENTATION
#include "../../../libs/stb/stb_truetype.h"

#include <algorithm>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>

namespace aerosui {

// ============================================================================
// UTF-8 helpers
// ============================================================================
uint32_t decodeUtf8(const char*& p, const char* end) {
    if (!p || (end && p >= end) || *p == 0) return 0;
    const unsigned char c0 = static_cast<unsigned char>(*p++);
    if (c0 < 0x80u) return c0;
    if ((c0 & 0xE0u) == 0xC0u) {
        if ((end && p >= end) || *p == 0) return '?';
        const unsigned char c1 = static_cast<unsigned char>(*p++);
        return ((c0 & 0x1Fu) << 6) | (c1 & 0x3Fu);
    }
    if ((c0 & 0xF0u) == 0xE0u) {
        if ((end && p + 1 >= end) || p[0] == 0 || p[1] == 0) return '?';
        const unsigned char c1 = static_cast<unsigned char>(*p++);
        const unsigned char c2 = static_cast<unsigned char>(*p++);
        return ((c0 & 0x0Fu) << 12) | ((c1 & 0x3Fu) << 6) | (c2 & 0x3Fu);
    }
    if ((c0 & 0xF8u) == 0xF0u) {
        if ((end && p + 2 >= end) || p[0] == 0 || p[1] == 0 || p[2] == 0) return '?';
        const unsigned char c1 = static_cast<unsigned char>(*p++);
        const unsigned char c2 = static_cast<unsigned char>(*p++);
        const unsigned char c3 = static_cast<unsigned char>(*p++);
        return ((c0 & 0x07u) << 18) | ((c1 & 0x3Fu) << 12) | ((c2 & 0x3Fu) << 6) | (c3 & 0x3Fu);
    }
    return '?';
}

size_t encodeUtf8(uint32_t cp, char out[4]) {
    if (cp < 0x80u) {
        out[0] = static_cast<char>(cp);
        return 1;
    }
    if (cp < 0x800u) {
        out[0] = static_cast<char>(0xC0u | (cp >> 6));
        out[1] = static_cast<char>(0x80u | (cp & 0x3Fu));
        return 2;
    }
    if (cp < 0x10000u) {
        out[0] = static_cast<char>(0xE0u | (cp >> 12));
        out[1] = static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu));
        out[2] = static_cast<char>(0x80u | (cp & 0x3Fu));
        return 3;
    }
    out[0] = static_cast<char>(0xF0u | (cp >> 18));
    out[1] = static_cast<char>(0x80u | ((cp >> 12) & 0x3Fu));
    out[2] = static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu));
    out[3] = static_cast<char>(0x80u | (cp & 0x3Fu));
    return 4;
}

static inline Rect intersectRect(const Rect& a, const Rect& b) {
    const float x0 = std::max(a.x, b.x);
    const float y0 = std::max(a.y, b.y);
    const float x1 = std::min(a.right(), b.right());
    const float y1 = std::min(a.bottom(), b.bottom());
    return Rect(x0, y0, std::max(0.0f, x1 - x0), std::max(0.0f, y1 - y0));
}

// ============================================================================
// Built-in 5x7 crisp bitmap fallback font (ASCII 0x20..0x7E)
// Used when no TTF is loaded (e.g. headless tests or missing system font).
// Each character is 5 columns x 7 rows packed as 7 bytes (low 5 bits per row).
// ============================================================================
static const uint8_t kFallbackFont5x7[96][7] = {
    {0x00,0x00,0x00,0x00,0x00,0x00,0x00}, // ' '
    {0x04,0x04,0x04,0x04,0x04,0x00,0x04}, // '!'
    {0x0A,0x0A,0x00,0x00,0x00,0x00,0x00}, // '"'
    {0x0A,0x1F,0x0A,0x0A,0x1F,0x0A,0x00}, // '#'
    {0x04,0x0F,0x14,0x0E,0x05,0x1E,0x04}, // '$'
    {0x18,0x19,0x02,0x04,0x08,0x13,0x03}, // '%'
    {0x08,0x14,0x14,0x08,0x15,0x12,0x0D}, // '&'
    {0x04,0x04,0x00,0x00,0x00,0x00,0x00}, // '''
    {0x02,0x04,0x08,0x08,0x08,0x04,0x02}, // '('
    {0x08,0x04,0x02,0x02,0x02,0x04,0x08}, // ')'
    {0x00,0x0A,0x04,0x1F,0x04,0x0A,0x00}, // '*'
    {0x00,0x04,0x04,0x1F,0x04,0x04,0x00}, // '+'
    {0x00,0x00,0x00,0x00,0x00,0x04,0x08}, // ','
    {0x00,0x00,0x00,0x1F,0x00,0x00,0x00}, // '-'
    {0x00,0x00,0x00,0x00,0x00,0x04,0x00}, // '.'
    {0x01,0x02,0x02,0x04,0x08,0x08,0x10}, // '/'
    {0x0E,0x11,0x13,0x15,0x19,0x11,0x0E}, // '0'
    {0x04,0x0C,0x04,0x04,0x04,0x04,0x0E}, // '1'
    {0x0E,0x11,0x01,0x06,0x08,0x10,0x1F}, // '2'
    {0x1F,0x02,0x04,0x06,0x01,0x11,0x0E}, // '3'
    {0x02,0x06,0x0A,0x12,0x1F,0x02,0x02}, // '4'
    {0x1F,0x10,0x1E,0x01,0x01,0x11,0x0E}, // '5'
    {0x06,0x08,0x10,0x1E,0x11,0x11,0x0E}, // '6'
    {0x1F,0x01,0x02,0x04,0x08,0x08,0x08}, // '7'
    {0x0E,0x11,0x11,0x0E,0x11,0x11,0x0E}, // '8'
    {0x0E,0x11,0x11,0x0F,0x01,0x02,0x0C}, // '9'
    {0x00,0x04,0x00,0x00,0x00,0x04,0x00}, // ':'
    {0x00,0x04,0x00,0x00,0x00,0x04,0x08}, // ';'
    {0x02,0x04,0x08,0x10,0x08,0x04,0x02}, // '<'
    {0x00,0x00,0x1F,0x00,0x1F,0x00,0x00}, // '='
    {0x08,0x04,0x02,0x01,0x02,0x04,0x08}, // '>'
    {0x0E,0x11,0x01,0x02,0x04,0x00,0x04}, // '?'
    {0x0E,0x11,0x17,0x15,0x17,0x10,0x0E}, // '@'
    {0x0E,0x11,0x11,0x1F,0x11,0x11,0x11}, // 'A'
    {0x1E,0x11,0x11,0x1E,0x11,0x11,0x1E}, // 'B'
    {0x0E,0x11,0x10,0x10,0x10,0x11,0x0E}, // 'C'
    {0x1E,0x11,0x11,0x11,0x11,0x11,0x1E}, // 'D'
    {0x1F,0x10,0x10,0x1E,0x10,0x10,0x1F}, // 'E'
    {0x1F,0x10,0x10,0x1E,0x10,0x10,0x10}, // 'F'
    {0x0E,0x11,0x10,0x17,0x11,0x11,0x0F}, // 'G'
    {0x11,0x11,0x11,0x1F,0x11,0x11,0x11}, // 'H'
    {0x0E,0x04,0x04,0x04,0x04,0x04,0x0E}, // 'I'
    {0x07,0x02,0x02,0x02,0x12,0x12,0x0C}, // 'J'
    {0x11,0x12,0x14,0x18,0x14,0x12,0x11}, // 'K'
    {0x10,0x10,0x10,0x10,0x10,0x10,0x1F}, // 'L'
    {0x11,0x1B,0x15,0x15,0x11,0x11,0x11}, // 'M'
    {0x11,0x19,0x15,0x13,0x11,0x11,0x11}, // 'N'
    {0x0E,0x11,0x11,0x11,0x11,0x11,0x0E}, // 'O'
    {0x1E,0x11,0x11,0x1E,0x10,0x10,0x10}, // 'P'
    {0x0E,0x11,0x11,0x11,0x15,0x12,0x0D}, // 'Q'
    {0x1E,0x11,0x11,0x1E,0x14,0x12,0x11}, // 'R'
    {0x0F,0x10,0x10,0x0E,0x01,0x01,0x1E}, // 'S'
    {0x1F,0x04,0x04,0x04,0x04,0x04,0x04}, // 'T'
    {0x11,0x11,0x11,0x11,0x11,0x11,0x0E}, // 'U'
    {0x11,0x11,0x11,0x11,0x11,0x0A,0x04}, // 'V'
    {0x11,0x11,0x11,0x15,0x15,0x1B,0x11}, // 'W'
    {0x11,0x11,0x0A,0x04,0x0A,0x11,0x11}, // 'X'
    {0x11,0x11,0x0A,0x04,0x04,0x04,0x04}, // 'Y'
    {0x1F,0x01,0x02,0x04,0x08,0x10,0x1F}, // 'Z'
    {0x0E,0x08,0x08,0x08,0x08,0x08,0x0E}, // '['
    {0x10,0x08,0x08,0x04,0x02,0x02,0x01}, // '\'
    {0x0E,0x02,0x02,0x02,0x02,0x02,0x0E}, // ']'
    {0x04,0x0A,0x11,0x00,0x00,0x00,0x00}, // '^'
    {0x00,0x00,0x00,0x00,0x00,0x00,0x1F}, // '_'
    {0x08,0x04,0x00,0x00,0x00,0x00,0x00}, // '`'
    {0x00,0x00,0x0E,0x01,0x0F,0x11,0x0F}, // 'a'
    {0x10,0x10,0x1E,0x11,0x11,0x11,0x1E}, // 'b'
    {0x00,0x00,0x0E,0x10,0x10,0x11,0x0E}, // 'c'
    {0x01,0x01,0x0F,0x11,0x11,0x11,0x0F}, // 'd'
    {0x00,0x00,0x0E,0x11,0x1F,0x10,0x0E}, // 'e'
    {0x06,0x09,0x08,0x1E,0x08,0x08,0x08}, // 'f'
    {0x00,0x0F,0x11,0x11,0x0F,0x01,0x0E}, // 'g'
    {0x10,0x10,0x1E,0x11,0x11,0x11,0x11}, // 'h'
    {0x04,0x00,0x0C,0x04,0x04,0x04,0x0E}, // 'i'
    {0x02,0x00,0x06,0x02,0x02,0x12,0x0C}, // 'j'
    {0x10,0x10,0x12,0x14,0x18,0x14,0x12}, // 'k'
    {0x0C,0x04,0x04,0x04,0x04,0x04,0x0E}, // 'l'
    {0x00,0x00,0x1A,0x15,0x15,0x11,0x11}, // 'm'
    {0x00,0x00,0x1E,0x11,0x11,0x11,0x11}, // 'n'
    {0x00,0x00,0x0E,0x11,0x11,0x11,0x0E}, // 'o'
    {0x00,0x00,0x1E,0x11,0x1E,0x10,0x10}, // 'p'
    {0x00,0x00,0x0F,0x11,0x0F,0x01,0x01}, // 'q'
    {0x00,0x00,0x16,0x19,0x10,0x10,0x10}, // 'r'
    {0x00,0x00,0x0F,0x10,0x0E,0x01,0x1E}, // 's'
    {0x08,0x08,0x1E,0x08,0x08,0x09,0x06}, // 't'
    {0x00,0x00,0x11,0x11,0x11,0x13,0x0D}, // 'u'
    {0x00,0x00,0x11,0x11,0x11,0x0A,0x04}, // 'v'
    {0x00,0x00,0x11,0x11,0x15,0x15,0x0A}, // 'w'
    {0x00,0x00,0x11,0x0A,0x04,0x0A,0x11}, // 'x'
    {0x00,0x00,0x11,0x11,0x0F,0x01,0x0E}, // 'y'
    {0x00,0x00,0x1F,0x02,0x04,0x08,0x1F}, // 'z'
    {0x02,0x04,0x04,0x08,0x04,0x04,0x02}, // '{'
    {0x04,0x04,0x04,0x04,0x04,0x04,0x04}, // '|'
    {0x08,0x04,0x04,0x02,0x04,0x04,0x08}, // '}'
    {0x00,0x00,0x08,0x15,0x02,0x00,0x00}, // '~'
    {0x1F,0x11,0x11,0x11,0x11,0x11,0x1F}  // fallback box
};

// ============================================================================
// FontAtlas
// ============================================================================
static const uint32_t kGlyphRanges[] = {
    0x0020, 0x00FF,
    0x0100, 0x017F,
    0x0400, 0x052F,
    0x0370, 0x03FF,
    0x2000, 0x206F,
    0x2070, 0x209F,
    0x20A0, 0x20BF,
    0x2100, 0x214F,
    0x2190, 0x21FF,
    0x2200, 0x22FF,
    0x2DE0, 0x2DFF,
    0xA640, 0xA69F,
    0
};

bool FontAtlas::build(const char* ttfPath, float pixelHeight) {
    if (ttfPath && ttfPath[0]) {
        std::ifstream f(ttfPath, std::ios::binary | std::ios::ate);
        if (f.is_open()) {
            const std::streamsize sz = f.tellg();
            if (sz > 0 && sz < 64 * 1024 * 1024) {
                f.seekg(0, std::ios::beg);
                std::vector<uint8_t> bytes(static_cast<size_t>(sz));
                if (f.read(reinterpret_cast<char*>(bytes.data()), sz)) {
                    return buildFromMemory(bytes.data(), bytes.size(), pixelHeight);
                }
            }
        }
    }
    return buildFromMemory(nullptr, 0, pixelHeight);
}

bool FontAtlas::buildFromMemory(const uint8_t* ttfBytes, size_t ttfSize, float pixelHeight) {
    glyphs.clear();
    fontSize = std::max(8.0f, pixelHeight);

    const bool hasTtf = (ttfBytes != nullptr && ttfSize > 64);
    stbtt_fontinfo fontInfo{};
    bool ttfOk = false;
    if (hasTtf) {
        const int offset = stbtt_GetFontOffsetForIndex(ttfBytes, 0);
        if (offset >= 0 && stbtt_InitFont(&fontInfo, ttfBytes, offset)) {
            ttfOk = true;
        }
    }

    // Atlas dimensions: 1024x1024 handles full Cyrillic+Greek+Math+19 32x32 icons comfortably;
    // fallback 512x256 is enough when no TTF is loaded.
    width = ttfOk ? 1024 : 512;
    height = ttfOk ? 1024 : 256;
    rgbaPixels.assign(static_cast<size_t>(width) * static_cast<size_t>(height) * 4u, 0);

    std::vector<stbrp_node> nodes(static_cast<size_t>(width));
    stbrp_context packCtx{};
    stbrp_init_target(&packCtx, width, height, nodes.data(), width);

    auto writeWhitePixel = [&](int x, int y, int rw, int rh) {
        for (int yy = 0; yy < rh; ++yy) {
            for (int xx = 0; xx < rw; ++xx) {
                const size_t idx = (static_cast<size_t>(y + yy) * width + (x + xx)) * 4u;
                rgbaPixels[idx + 0] = 255;
                rgbaPixels[idx + 1] = 255;
                rgbaPixels[idx + 2] = 255;
                rgbaPixels[idx + 3] = 255;
            }
        }
    };

    // Pack 4x4 white block first (sample center for zero-bleed UVs)
    {
        stbrp_rect wr{0, 4, 4, 0, 0, 0};
        stbrp_pack_rects(&packCtx, &wr, 1);
        writeWhitePixel(wr.x, wr.y, 4, 4);
        whiteUv = Vec2((wr.x + 2.0f) / static_cast<float>(width),
                       (wr.y + 2.0f) / static_cast<float>(height));
    }

    // Pack 19 Carbon 32x32 PNG icons from ui_png_icons.h
    {
        stbrp_rect iconRects[aeroui::kUiPngIconCount];
        for (int i = 0; i < aeroui::kUiPngIconCount; ++i) {
            iconRects[i] = stbrp_rect{i, 34, 34, 0, 0, 0}; // 1px padding around 32x32
        }
        stbrp_pack_rects(&packCtx, iconRects, aeroui::kUiPngIconCount);
        for (int i = 0; i < aeroui::kUiPngIconCount; ++i) {
            if (!iconRects[i].was_packed) {
                icons[i].valid = false;
                continue;
            }
            const int dstX = iconRects[i].x + 1;
            const int dstY = iconRects[i].y + 1;
            const uint8_t* mask = aeroui::kUiPngIconsAlpha[i];
            for (int py = 0; py < 32; ++py) {
                for (int px = 0; px < 32; ++px) {
                    const uint8_t a = mask[py * 32 + px];
                    const size_t out = (static_cast<size_t>(dstY + py) * width + (dstX + px)) * 4u;
                    rgbaPixels[out + 0] = 255;
                    rgbaPixels[out + 1] = 255;
                    rgbaPixels[out + 2] = 255;
                    rgbaPixels[out + 3] = a;
                }
            }
            icons[i].uv0 = Vec2(static_cast<float>(dstX) / width, static_cast<float>(dstY) / height);
            icons[i].uv1 = Vec2(static_cast<float>(dstX + 32) / width, static_cast<float>(dstY + 32) / height);
            icons[i].w = 32;
            icons[i].h = 32;
            icons[i].valid = true;
        }
    }

    if (ttfOk) {
        const float scale = stbtt_ScaleForPixelHeight(&fontInfo, fontSize);
        int iAscent = 0, iDescent = 0, iLineGap = 0;
        stbtt_GetFontVMetrics(&fontInfo, &iAscent, &iDescent, &iLineGap);
        ascent = iAscent * scale;
        descent = iDescent * scale;
        lineHeight = std::ceil((iAscent - iDescent + iLineGap) * scale);
        if (lineHeight < fontSize) lineHeight = std::ceil(fontSize * 1.15f);

        struct PendingGlyph {
            uint32_t cp;
            int glyphIdx;
            int w, h, xoff, yoff;
            float adv;
        };
        std::vector<PendingGlyph> pending;
        std::vector<stbrp_rect> grects;

        for (int ri = 0; kGlyphRanges[ri] != 0 && kGlyphRanges[ri + 1] != 0; ri += 2) {
            for (uint32_t cp = kGlyphRanges[ri]; cp <= kGlyphRanges[ri + 1]; ++cp) {
                const int gi = stbtt_FindGlyphIndex(&fontInfo, static_cast<int>(cp));
                if (gi == 0 && cp != 0x20) continue;
                int advW = 0, lsb = 0;
                stbtt_GetGlyphHMetrics(&fontInfo, gi, &advW, &lsb);
                int ix0 = 0, iy0 = 0, ix1 = 0, iy1 = 0;
                stbtt_GetGlyphBitmapBox(&fontInfo, gi, scale, scale, &ix0, &iy0, &ix1, &iy1);
                const int gw = ix1 - ix0;
                const int gh = iy1 - iy0;

                PendingGlyph pg{};
                pg.cp = cp;
                pg.glyphIdx = gi;
                pg.w = gw;
                pg.h = gh;
                pg.xoff = ix0;
                pg.yoff = iy0;
                pg.adv = advW * scale;

                if (gw > 0 && gh > 0) {
                    stbrp_rect r{static_cast<int>(pending.size()), gw + 2, gh + 2, 0, 0, 0};
                    grects.push_back(r);
                } else {
                    GlyphMetric gm{};
                    gm.advanceX = pg.adv;
                    glyphs[cp] = gm;
                }
                pending.push_back(pg);
            }
        }

        if (!grects.empty()) {
            stbrp_pack_rects(&packCtx, grects.data(), static_cast<int>(grects.size()));
            std::vector<uint8_t> scratch;
            for (const stbrp_rect& r : grects) {
                if (!r.was_packed) continue;
                const PendingGlyph& pg = pending[static_cast<size_t>(r.id)];
                scratch.assign(static_cast<size_t>(pg.w) * pg.h, 0);
                stbtt_MakeGlyphBitmap(&fontInfo, scratch.data(), pg.w, pg.h, pg.w,
                                      scale, scale, pg.glyphIdx);
                const int dstX = r.x + 1;
                const int dstY = r.y + 1;
                for (int py = 0; py < pg.h; ++py) {
                    for (int px = 0; px < pg.w; ++px) {
                        const uint8_t a = scratch[static_cast<size_t>(py) * pg.w + px];
                        const size_t out = (static_cast<size_t>(dstY + py) * width + (dstX + px)) * 4u;
                        rgbaPixels[out + 0] = 255;
                        rgbaPixels[out + 1] = 255;
                        rgbaPixels[out + 2] = 255;
                        rgbaPixels[out + 3] = a;
                    }
                }
                GlyphMetric gm{};
                gm.x0 = static_cast<float>(pg.xoff);
                gm.y0 = ascent + static_cast<float>(pg.yoff);
                gm.x1 = gm.x0 + static_cast<float>(pg.w);
                gm.y1 = gm.y0 + static_cast<float>(pg.h);
                gm.u0 = static_cast<float>(dstX) / width;
                gm.v0 = static_cast<float>(dstY) / height;
                gm.u1 = static_cast<float>(dstX + pg.w) / width;
                gm.v1 = static_cast<float>(dstY + pg.h) / height;
                gm.advanceX = pg.adv;
                glyphs[pg.cp] = gm;
            }
        }
    } else {
        // Fallback 5x7 pixel font scaled 2x -> 10x14px crisp readable glyphs
        const int pixScale = (fontSize >= 14.0f) ? 2 : 1;
        const int gw = 5 * pixScale;
        const int gh = 7 * pixScale;
        ascent = static_cast<float>(7 * pixScale);
        descent = -2.0f;
        lineHeight = static_cast<float>(gh + 4);

        stbrp_rect grects[96];
        for (int i = 0; i < 96; ++i) {
            grects[i] = stbrp_rect{i, gw + 2, gh + 2, 0, 0, 0};
        }
        stbrp_pack_rects(&packCtx, grects, 96);
        for (int i = 0; i < 96; ++i) {
            if (!grects[i].was_packed) continue;
            const int dstX = grects[i].x + 1;
            const int dstY = grects[i].y + 1;
            for (int row = 0; row < 7; ++row) {
                const uint8_t bits = kFallbackFont5x7[i][row];
                for (int col = 0; col < 5; ++col) {
                    const uint8_t a = ((bits >> (4 - col)) & 1u) ? 255 : 0;
                    if (!a) continue;
                    for (int sy = 0; sy < pixScale; ++sy) {
                        for (int sx = 0; sx < pixScale; ++sx) {
                            const int px = dstX + col * pixScale + sx;
                            const int py = dstY + row * pixScale + sy;
                            const size_t out = (static_cast<size_t>(py) * width + px) * 4u;
                            rgbaPixels[out + 0] = 255;
                            rgbaPixels[out + 1] = 255;
                            rgbaPixels[out + 2] = 255;
                            rgbaPixels[out + 3] = 255;
                        }
                    }
                }
            }
            const uint32_t cp = (i < 95) ? static_cast<uint32_t>(0x20 + i) : 0xFFFDu;
            GlyphMetric gm{};
            gm.x0 = 0.0f;
            gm.y0 = 0.0f;
            gm.x1 = static_cast<float>(gw);
            gm.y1 = static_cast<float>(gh);
            gm.u0 = static_cast<float>(dstX) / width;
            gm.v0 = static_cast<float>(dstY) / height;
            gm.u1 = static_cast<float>(dstX + gw) / width;
            gm.v1 = static_cast<float>(dstY + gh) / height;
            gm.advanceX = static_cast<float>(gw + pixScale);
            glyphs[cp] = gm;
        }
    }

    dirty = true;
    return true;
}

const GlyphMetric* FontAtlas::findGlyph(uint32_t codepoint) const {
    auto it = glyphs.find(codepoint);
    if (it != glyphs.end()) return &it->second;
    it = glyphs.find('?');
    if (it != glyphs.end()) return &it->second;
    it = glyphs.find(0xFFFDu);
    if (it != glyphs.end()) return &it->second;
    return nullptr;
}

Vec2 FontAtlas::calcTextSize(const char* text, const char* textEnd,
                             float wrapWidth, float fontScale) const {
    if (!text) return {0.0f, 0.0f};
    const float sc = (fontScale > 0.0f) ? fontScale : 1.0f;
    float lineW = 0.0f;
    float maxW = 0.0f;
    float totalH = lineHeight * sc;
    const char* p = text;
    while ((!textEnd || p < textEnd) && *p != 0) {
        const uint32_t cp = decodeUtf8(p, textEnd);
        if (cp == '\n') {
            maxW = std::max(maxW, lineW);
            lineW = 0.0f;
            totalH += lineHeight * sc;
            continue;
        }
        const GlyphMetric* gm = findGlyph(cp);
        const float adv = gm ? (gm->advanceX * sc) : (8.0f * sc);
        if (wrapWidth > 0.0f && lineW > 0.0f && lineW + adv > wrapWidth) {
            maxW = std::max(maxW, lineW);
            lineW = adv;
            totalH += lineHeight * sc;
        } else {
            lineW += adv;
        }
    }
    maxW = std::max(maxW, lineW);
    return {maxW, totalH};
}

const IconRect& FontAtlas::icon(int slot) const {
    static const IconRect kEmpty{};
    if (slot < 0 || slot >= aeroui::kUiPngIconCount) return kEmpty;
    return icons[slot];
}

// ============================================================================
// DrawList
// ============================================================================
void DrawList::clear() {
    vtx.clear();
    idx.clear();
    cmds.clear();
    clipStack.clear();
    clipStack.emplace_back(0.0f, 0.0f, 1e6f, 1e6f);
}

void DrawList::pushClipRect(const Rect& r, bool intersectWithCurrent) {
    Rect nr = r;
    if (intersectWithCurrent && !clipStack.empty()) {
        nr = intersectRect(clipStack.back(), r);
    }
    clipStack.push_back(nr);
}

void DrawList::popClipRect() {
    if (clipStack.size() > 1) clipStack.pop_back();
}

Rect DrawList::currentClipRect() const {
    return clipStack.empty() ? Rect(0.0f, 0.0f, 1e6f, 1e6f) : clipStack.back();
}

void DrawList::ensureCmd(uint64_t texId) {
    const Rect clip = currentClipRect();
    if (!cmds.empty()) {
        DrawCmd& back = cmds.back();
        if (back.textureId == texId &&
            std::fabs(back.clipRect.x - clip.x) < 0.5f &&
            std::fabs(back.clipRect.y - clip.y) < 0.5f &&
            std::fabs(back.clipRect.w - clip.w) < 0.5f &&
            std::fabs(back.clipRect.h - clip.h) < 0.5f) {
            return;
        }
    }
    DrawCmd c{};
    c.clipRect = clip;
    c.textureId = texId;
    c.idxOffset = static_cast<uint32_t>(idx.size());
    c.elemCount = 0;
    cmds.push_back(c);
}

void DrawList::pushQuadUV(Vec2 pMin, Vec2 pMax, Vec2 uv0, Vec2 uv1, Color32 col) {
    const uint32_t base = static_cast<uint32_t>(vtx.size());
    vtx.push_back({pMin.x, pMin.y, uv0.x, uv0.y, col});
    vtx.push_back({pMax.x, pMin.y, uv1.x, uv0.y, col});
    vtx.push_back({pMax.x, pMax.y, uv1.x, uv1.y, col});
    vtx.push_back({pMin.x, pMax.y, uv0.x, uv1.y, col});
    idx.push_back(base + 0); idx.push_back(base + 1); idx.push_back(base + 2);
    idx.push_back(base + 0); idx.push_back(base + 2); idx.push_back(base + 3);
    cmds.back().elemCount += 6;
}

void DrawList::addRectFilled(Vec2 pMin, Vec2 pMax, Color32 col, float rounding) {
    if ((col >> 24) == 0) return;
    if (pMax.x <= pMin.x || pMax.y <= pMin.y) return;
    ensureCmd(0);
    const float r = std::min({std::max(0.0f, rounding), (pMax.x - pMin.x) * 0.5f, (pMax.y - pMin.y) * 0.5f});
    if (r < 0.8f) {
        pushQuadUV(pMin, pMax, whiteUv, whiteUv, col);
        return;
    }
    // Rounded box polygon fan around center (4 corners * 4 segments)
    const int segs = 4;
    const Vec2 centers[4] = {
        {pMax.x - r, pMin.y + r}, // TR
        {pMax.x - r, pMax.y - r}, // BR
        {pMin.x + r, pMax.y - r}, // BL
        {pMin.x + r, pMin.y + r}  // TL
    };
    const float baseAngles[4] = {-1.5707963f, 0.0f, 1.5707963f, 3.14159265f};
    const Vec2 mid((pMin.x + pMax.x) * 0.5f, (pMin.y + pMax.y) * 0.5f);
    const uint32_t centerIdx = static_cast<uint32_t>(vtx.size());
    vtx.push_back({mid.x, mid.y, whiteUv.x, whiteUv.y, col});
    const uint32_t ringStart = static_cast<uint32_t>(vtx.size());
    for (int c = 0; c < 4; ++c) {
        for (int s = 0; s <= segs; ++s) {
            const float ang = baseAngles[c] + (1.5707963f * s) / segs;
            vtx.push_back({centers[c].x + std::cos(ang) * r,
                           centers[c].y + std::sin(ang) * r,
                           whiteUv.x, whiteUv.y, col});
        }
    }
    const uint32_t ringCount = static_cast<uint32_t>(vtx.size()) - ringStart;
    for (uint32_t i = 0; i < ringCount; ++i) {
        const uint32_t nxt = (i + 1) % ringCount;
        idx.push_back(centerIdx);
        idx.push_back(ringStart + i);
        idx.push_back(ringStart + nxt);
        cmds.back().elemCount += 3;
    }
}

void DrawList::addRectFilledMultiColor(Vec2 pMin, Vec2 pMax,
                                       Color32 colTL, Color32 colTR,
                                       Color32 colBR, Color32 colBL) {
    if (pMax.x <= pMin.x || pMax.y <= pMin.y) return;
    ensureCmd(0);
    const uint32_t base = static_cast<uint32_t>(vtx.size());
    vtx.push_back({pMin.x, pMin.y, whiteUv.x, whiteUv.y, colTL});
    vtx.push_back({pMax.x, pMin.y, whiteUv.x, whiteUv.y, colTR});
    vtx.push_back({pMax.x, pMax.y, whiteUv.x, whiteUv.y, colBR});
    vtx.push_back({pMin.x, pMax.y, whiteUv.x, whiteUv.y, colBL});
    idx.push_back(base + 0); idx.push_back(base + 1); idx.push_back(base + 2);
    idx.push_back(base + 0); idx.push_back(base + 2); idx.push_back(base + 3);
    cmds.back().elemCount += 6;
}

void DrawList::addRect(Vec2 pMin, Vec2 pMax, Color32 col, float rounding, float thickness) {
    if ((col >> 24) == 0 || thickness <= 0.0f) return;
    const float r = std::min({std::max(0.0f, rounding), (pMax.x - pMin.x) * 0.5f, (pMax.y - pMin.y) * 0.5f});
    if (r < 0.8f) {
        const Vec2 pts[4] = {pMin, {pMax.x, pMin.y}, pMax, {pMin.x, pMax.y}};
        addPolyline(pts, 4, col, true, thickness);
        return;
    }
    const int segs = 4;
    const Vec2 centers[4] = {
        {pMax.x - r, pMin.y + r},
        {pMax.x - r, pMax.y - r},
        {pMin.x + r, pMax.y - r},
        {pMin.x + r, pMin.y + r}
    };
    const float baseAngles[4] = {-1.5707963f, 0.0f, 1.5707963f, 3.14159265f};
    std::vector<Vec2> pts;
    pts.reserve(20);
    for (int c = 0; c < 4; ++c) {
        for (int s = 0; s <= segs; ++s) {
            const float ang = baseAngles[c] + (1.5707963f * s) / segs;
            pts.push_back({centers[c].x + std::cos(ang) * r,
                           centers[c].y + std::sin(ang) * r});
        }
    }
    addPolyline(pts.data(), static_cast<int>(pts.size()), col, true, thickness);
}

void DrawList::addLine(Vec2 a, Vec2 b, Color32 col, float thickness) {
    const Vec2 pts[2] = {a, b};
    addPolyline(pts, 2, col, false, thickness);
}

void DrawList::addPolyline(const Vec2* pts, int count, Color32 col, bool closed, float thickness) {
    if (!pts || count < 2 || (col >> 24) == 0 || thickness <= 0.0f) return;
    ensureCmd(0);
    const float halfT = thickness * 0.5f;
    const int segCount = closed ? count : (count - 1);
    for (int i = 0; i < segCount; ++i) {
        const Vec2 a = pts[i];
        const Vec2 b = pts[(i + 1) % count];
        const float dx = b.x - a.x;
        const float dy = b.y - a.y;
        const float len = std::sqrt(dx * dx + dy * dy);
        if (len < 1e-5f) continue;
        const float nx = (-dy / len) * halfT;
        const float ny = (dx / len) * halfT;
        const uint32_t base = static_cast<uint32_t>(vtx.size());
        vtx.push_back({a.x + nx, a.y + ny, whiteUv.x, whiteUv.y, col});
        vtx.push_back({b.x + nx, b.y + ny, whiteUv.x, whiteUv.y, col});
        vtx.push_back({b.x - nx, b.y - ny, whiteUv.x, whiteUv.y, col});
        vtx.push_back({a.x - nx, a.y - ny, whiteUv.x, whiteUv.y, col});
        idx.push_back(base + 0); idx.push_back(base + 1); idx.push_back(base + 2);
        idx.push_back(base + 0); idx.push_back(base + 2); idx.push_back(base + 3);
        cmds.back().elemCount += 6;
    }
}

void DrawList::addTriangleFilled(Vec2 a, Vec2 b, Vec2 c, Color32 col) {
    if ((col >> 24) == 0) return;
    ensureCmd(0);
    const uint32_t base = static_cast<uint32_t>(vtx.size());
    vtx.push_back({a.x, a.y, whiteUv.x, whiteUv.y, col});
    vtx.push_back({b.x, b.y, whiteUv.x, whiteUv.y, col});
    vtx.push_back({c.x, c.y, whiteUv.x, whiteUv.y, col});
    idx.push_back(base + 0); idx.push_back(base + 1); idx.push_back(base + 2);
    cmds.back().elemCount += 3;
}

void DrawList::addCircleFilled(Vec2 center, float radius, Color32 col, int segments) {
    if ((col >> 24) == 0 || radius <= 0.1f) return;
    const int n = std::max(6, segments);
    ensureCmd(0);
    const uint32_t cIdx = static_cast<uint32_t>(vtx.size());
    vtx.push_back({center.x, center.y, whiteUv.x, whiteUv.y, col});
    for (int i = 0; i < n; ++i) {
        const float ang = (6.2831853f * i) / n;
        vtx.push_back({center.x + std::cos(ang) * radius,
                       center.y + std::sin(ang) * radius,
                       whiteUv.x, whiteUv.y, col});
    }
    for (int i = 0; i < n; ++i) {
        idx.push_back(cIdx);
        idx.push_back(cIdx + 1 + static_cast<uint32_t>(i));
        idx.push_back(cIdx + 1 + static_cast<uint32_t>((i + 1) % n));
        cmds.back().elemCount += 3;
    }
}

void DrawList::addCircle(Vec2 center, float radius, Color32 col, int segments, float thickness) {
    if ((col >> 24) == 0 || radius <= 0.1f) return;
    const int n = std::max(6, segments);
    std::vector<Vec2> pts(static_cast<size_t>(n));
    for (int i = 0; i < n; ++i) {
        const float ang = (6.2831853f * i) / n;
        pts[static_cast<size_t>(i)] = {center.x + std::cos(ang) * radius,
                                       center.y + std::sin(ang) * radius};
    }
    addPolyline(pts.data(), n, col, true, thickness);
}

void DrawList::addImage(uint64_t texId, Vec2 pMin, Vec2 pMax, Vec2 uv0, Vec2 uv1, Color32 tint) {
    if ((tint >> 24) == 0) return;
    ensureCmd(texId);
    pushQuadUV(pMin, pMax, uv0, uv1, tint);
}

void DrawList::addText(Vec2 pos, Color32 col, const char* text, const char* textEnd, float fontScale) {
    if (!font || !text || (col >> 24) == 0) return;
    const float sc = (fontScale > 0.0f) ? fontScale : 1.0f;
    ensureCmd(font->gpuTexId);
    float x = std::floor(pos.x);
    float y = std::floor(pos.y);
    const char* p = text;
    while ((!textEnd || p < textEnd) && *p != 0) {
        const uint32_t cp = decodeUtf8(p, textEnd);
        if (cp == '\n') {
            x = std::floor(pos.x);
            y += font->lineHeight * sc;
            continue;
        }
        const GlyphMetric* gm = font->findGlyph(cp);
        if (!gm) continue;
        if (gm->x1 > gm->x0 && gm->y1 > gm->y0) {
            pushQuadUV({x + gm->x0 * sc, y + gm->y0 * sc},
                       {x + gm->x1 * sc, y + gm->y1 * sc},
                       {gm->u0, gm->v0}, {gm->u1, gm->v1}, col);
        }
        x += gm->advanceX * sc;
    }
}

void DrawList::addTextWrapped(Vec2 pos, float wrapWidth, Color32 col, const char* text, float fontScale) {
    if (!font || !text || (col >> 24) == 0) return;
    if (wrapWidth <= 0.0f) {
        addText(pos, col, text, nullptr, fontScale);
        return;
    }
    const float sc = (fontScale > 0.0f) ? fontScale : 1.0f;
    ensureCmd(font->gpuTexId);
    float x = std::floor(pos.x);
    float y = std::floor(pos.y);
    const char* p = text;
    while (*p != 0) {
        const uint32_t cp = decodeUtf8(p, nullptr);
        if (cp == '\n') {
            x = std::floor(pos.x);
            y += font->lineHeight * sc;
            continue;
        }
        const GlyphMetric* gm = font->findGlyph(cp);
        const float adv = gm ? (gm->advanceX * sc) : (8.0f * sc);
        if (x > pos.x && (x - pos.x) + adv > wrapWidth) {
            x = std::floor(pos.x);
            y += font->lineHeight * sc;
        }
        if (gm && gm->x1 > gm->x0 && gm->y1 > gm->y0) {
            pushQuadUV({x + gm->x0 * sc, y + gm->y0 * sc},
                       {x + gm->x1 * sc, y + gm->y1 * sc},
                       {gm->u0, gm->v0}, {gm->u1, gm->v1}, col);
        }
        x += adv;
    }
}

// ============================================================================
// InputState
// ============================================================================
void InputState::newFrame(float dt, Vec2 dispSize, double nowSec) {
    (void)nowSec;
    deltaTime = (dt > 0.0f && dt < 0.5f) ? dt : (1.0f / 60.0f);
    displaySize = dispSize;
    mouseDelta = {mousePos.x - mousePrevPos.x, mousePos.y - mousePrevPos.y};
    mousePrevPos = mousePos;
}

void InputState::endFrame() {
    for (int i = 0; i < 3; ++i) {
        mouseClicked[i] = false;
        mouseReleased[i] = false;
        mouseDoubleClicked[i] = false;
    }
    std::memset(keysPressed, 0, sizeof(keysPressed));
    mouseWheel = 0.0f;
    inputChars.clear();
}

void InputState::feedMousePos(float x, float y) {
    mousePos = {x, y};
}

void InputState::feedMouseButton(int btn, bool down, double nowSec) {
    if (btn < 0 || btn >= 3) return;
    if (down && !mouseDown[btn]) {
        mouseClicked[btn] = true;
        const float dx = mousePos.x - lastClickPos[btn].x;
        const float dy = mousePos.y - lastClickPos[btn].y;
        if ((nowSec - lastClickTime[btn]) < 0.30 && (dx * dx + dy * dy) < 25.0f) {
            mouseDoubleClicked[btn] = true;
        }
        lastClickTime[btn] = nowSec;
        lastClickPos[btn] = mousePos;
    } else if (!down && mouseDown[btn]) {
        mouseReleased[btn] = true;
    }
    mouseDown[btn] = down;
}

void InputState::feedMouseWheel(float dy) {
    mouseWheel += dy;
}

void InputState::feedKey(Key k, bool down) {
    const int idx = static_cast<int>(k);
    if (idx <= 0 || idx >= static_cast<int>(Key::Count)) return;
    if (down && !keysDown[idx]) keysPressed[idx] = true;
    keysDown[idx] = down;
}

void InputState::feedChar(uint32_t codepoint) {
    if (codepoint < 32u || codepoint == 127u) return;
    char buf[4];
    const size_t n = encodeUtf8(codepoint, buf);
    inputChars.append(buf, n);
}

// ============================================================================
// Themes
// ============================================================================
ThemePalette makeDarkPalette() {
    ThemePalette p;
    p.bgWindow = rgba(28, 30, 35, 255);
    p.bgPanel = rgba(36, 39, 45, 248);
    p.bgHeader = rgba(48, 53, 62, 255);
    p.bgHeaderHover = rgba(61, 68, 80, 255);
    p.bgFrame = rgba(23, 25, 30, 255);
    p.bgFrameHover = rgba(33, 37, 45, 255);
    p.bgButton = rgba(52, 58, 69, 255);
    p.bgButtonHover = rgba(68, 77, 92, 255);
    p.bgButtonActive = rgba(46, 117, 211, 255);
    p.accent = rgba(70, 152, 248, 255);
    p.border = rgba(64, 70, 82, 255);
    p.separator = rgba(58, 63, 74, 255);
    p.text = rgba(232, 236, 242, 255);
    p.textMuted = rgba(154, 163, 178, 255);
    p.popupBg = rgba(28, 31, 37, 250);
    p.scrollbarBg = rgba(22, 24, 29, 190);
    p.scrollbarGrab = rgba(86, 94, 110, 220);
    return p;
}

ThemePalette makeLightPalette() {
    ThemePalette p;
    p.bgWindow = rgba(234, 237, 242, 255);
    p.bgPanel = rgba(244, 246, 249, 252);
    p.bgHeader = rgba(222, 227, 235, 255);
    p.bgHeaderHover = rgba(204, 212, 224, 255);
    p.bgFrame = rgba(255, 255, 255, 255);
    p.bgFrameHover = rgba(238, 242, 248, 255);
    p.bgButton = rgba(226, 231, 239, 255);
    p.bgButtonHover = rgba(206, 215, 228, 255);
    p.bgButtonActive = rgba(41, 112, 204, 255);
    p.accent = rgba(33, 108, 206, 255);
    p.border = rgba(188, 196, 209, 255);
    p.separator = rgba(205, 212, 222, 255);
    p.text = rgba(26, 30, 38, 255);
    p.textMuted = rgba(96, 106, 122, 255);
    p.popupBg = rgba(250, 251, 253, 252);
    p.scrollbarBg = rgba(225, 229, 236, 200);
    p.scrollbarGrab = rgba(164, 174, 190, 220);
    return p;
}

// ============================================================================
// Context lifecycle & IDs
// ============================================================================
bool Context::init(const char* ttfPath, float fontSize) {
    return atlas.build(ttfPath, fontSize);
}

void Context::setTheme(int themeId) {
    theme = (themeId == 1) ? makeLightPalette() : makeDarkPalette();
}

void Context::beginFrame(float dt, Vec2 displaySize, double nowSec) {
    input.newFrame(dt, displaySize, nowSec);
    bgDraw.clear();
    fgDraw.clear();
    bgDraw.font = &atlas;
    fgDraw.font = &atlas;
    bgDraw.whiteUv = atlas.whiteUv;
    fgDraw.whiteUv = atlas.whiteUv;

    panelStack_.clear();
    idStack_.clear();
    idStack_.push_back(2166136261u);
    hotId_ = 0;
    lastItemId_ = 0;
    lastItemHovered_ = false;
    lastItemClicked_[0] = lastItemClicked_[1] = lastItemClicked_[2] = false;
    pendingTooltip_.clear();
    wantCaptureMouse = false;
    wantCaptureKeyboard = (editId_ != 0);
    menuBarActive_ = false;
    inMenuPopup_ = false;
    table_ = TableState{};

    if (!input.mouseDown[0]) activeId_ = 0;
}

void Context::endFrame() {
    if (!pendingTooltip_.empty()) {
        const Vec2 ts = atlas.calcTextSize(pendingTooltip_.c_str());
        const float w = ts.x + 16.0f;
        const float h = ts.y + 10.0f;
        float tx = input.mousePos.x + 14.0f;
        float ty = input.mousePos.y + 16.0f;
        if (tx + w > input.displaySize.x - 4.0f) tx = std::max(4.0f, input.displaySize.x - w - 4.0f);
        if (ty + h > input.displaySize.y - 4.0f) ty = std::max(4.0f, input.mousePos.y - h - 8.0f);
        fgDraw.addRectFilled({tx, ty}, {tx + w, ty + h}, theme.popupBg, theme.rounding);
        fgDraw.addRect({tx, ty}, {tx + w, ty + h}, theme.border, theme.rounding, 1.0f);
        fgDraw.addText({tx + 8.0f, ty + 5.0f}, theme.text, pendingTooltip_.c_str());
    }

    // Close popups on outside click
    if (input.mouseClicked[0] && !wantCaptureMouse) {
        openComboId_ = 0;
        openPopupId_ = 0;
        openMenuId_ = 0;
    }

    queuedActivateId_ = 0;
    input.endFrame();
}

void Context::pushId(const char* str) {
    const uint32_t seed = idStack_.empty() ? 2166136261u : idStack_.back();
    idStack_.push_back(fnv1aHash(str, seed));
}

void Context::pushId(int v) {
    const uint32_t seed = idStack_.empty() ? 2166136261u : idStack_.back();
    idStack_.push_back(fnv1aHashBytes(&v, sizeof(v), seed));
}

void Context::popId() {
    if (idStack_.size() > 1) idStack_.pop_back();
}

uint32_t Context::makeId(const char* label) const {
    const uint32_t seed = idStack_.empty() ? 2166136261u : idStack_.back();
    if (!label) return seed;
    const char* hashPos = std::strstr(label, "###");
    if (hashPos) return fnv1aHash(hashPos + 3, seed);
    return fnv1aHash(label, seed);
}

std::string Context::formatLabel(const char* label) const {
    if (!label) return {};
    const char* h2 = std::strstr(label, "##");
    if (!h2) return std::string(label);
    return std::string(label, static_cast<size_t>(h2 - label));
}

PanelState* Context::curPanel() {
    return panelStack_.empty() ? nullptr : &panelStack_.back();
}

const PanelState* Context::curPanel() const {
    return panelStack_.empty() ? nullptr : &panelStack_.back();
}

float Context::lineFrameHeight() const {
    return std::max(22.0f, atlas.lineHeight + 6.0f);
}

float Context::defaultItemWidth() const {
    const PanelState* p = curPanel();
    if (!p) return 180.0f;
    if (p->nextItemWidth > 0.0f) return p->nextItemWidth;
    return std::max(80.0f, p->innerRect.w * 0.56f);
}

// ============================================================================
// Panels & Containers
// ============================================================================
bool Context::beginPanel(const char* name, const Rect& bounds, bool drawBg, bool drawBorder) {
    const uint32_t pid = makeId(name);
    pushId(name);

    PanelState ps{};
    ps.id = pid;
    ps.bounds = bounds;
    ps.innerRect = Rect(bounds.x + theme.paddingX, bounds.y + theme.paddingY,
                        std::max(1.0f, bounds.w - theme.paddingX * 2.0f),
                        std::max(1.0f, bounds.h - theme.paddingY * 2.0f));
    auto sit = scrollMap_.find(pid);
    ps.scrollY = (sit != scrollMap_.end()) ? sit->second : 0.0f;
    ps.cursor = {ps.innerRect.x, ps.innerRect.y - ps.scrollY};
    ps.contentMax = {ps.innerRect.x, ps.innerRect.y};

    DrawList* dl = getDrawList();
    if (drawBg) {
        dl->addRectFilled({bounds.x, bounds.y}, {bounds.right(), bounds.bottom()}, theme.bgPanel, 0.0f);
    }
    if (drawBorder) {
        dl->addRect({bounds.x, bounds.y}, {bounds.right(), bounds.bottom()}, theme.border, 0.0f, 1.0f);
    }
    dl->pushClipRect(ps.innerRect, true);

    if (bounds.contains(input.mousePos)) {
        wantCaptureMouse = true;
    }

    panelStack_.push_back(ps);
    return bounds.w > 2.0f && bounds.h > 2.0f;
}

void Context::endPanel() {
    if (panelStack_.empty()) return;
    PanelState ps = panelStack_.back();
    panelStack_.pop_back();
    popId();

    DrawList* dl = ps.isPopup ? &fgDraw : &bgDraw;
    const float contentH = std::max(0.0f, (ps.contentMax.y + ps.scrollY) - ps.innerRect.y);
    const float maxScroll = std::max(0.0f, contentH - ps.innerRect.h);
    if (ps.bounds.contains(input.mousePos) && std::fabs(input.mouseWheel) > 1e-4f && maxScroll > 0.0f) {
        ps.scrollY -= input.mouseWheel * 32.0f;
    }
    ps.scrollY = std::max(0.0f, std::min(ps.scrollY, maxScroll));
    scrollMap_[ps.id] = ps.scrollY;

    // Draw vertical scrollbar when content overflows
    if (maxScroll > 1.0f && ps.innerRect.h > 12.0f) {
        const float sbW = 6.0f;
        const float sbX = ps.bounds.right() - sbW - 2.0f;
        const float ratio = ps.innerRect.h / std::max(ps.innerRect.h, contentH);
        const float grabH = std::max(18.0f, ps.innerRect.h * ratio);
        const float grabT = ps.scrollY / maxScroll;
        const float grabY = ps.innerRect.y + (ps.innerRect.h - grabH) * grabT;
        dl->addRectFilled({sbX, ps.innerRect.y}, {sbX + sbW, ps.innerRect.bottom()}, theme.scrollbarBg, 3.0f);
        dl->addRectFilled({sbX, grabY}, {sbX + sbW, grabY + grabH}, theme.scrollbarGrab, 3.0f);
    }

    dl->popClipRect();
}

bool Context::beginChild(const char* id, Vec2 size, bool border) {
    PanelState* parent = curPanel();
    if (!parent) return false;
    const Vec2 avail = getContentRegionAvail();
    const float w = (size.x > 0.0f) ? size.x : avail.x;
    const float h = (size.y > 0.0f) ? size.y : std::max(40.0f, avail.y);
    const Vec2 p = allocItem({w, h});
    Rect r(p.x, p.y, w, h);

    const uint32_t cid = makeId(id);
    pushId(id);

    PanelState ps{};
    ps.id = cid;
    ps.bounds = r;
    ps.innerRect = Rect(r.x + 4.0f, r.y + 4.0f, std::max(1.0f, r.w - 8.0f), std::max(1.0f, r.h - 8.0f));
    auto sit = scrollMap_.find(cid);
    ps.scrollY = (sit != scrollMap_.end()) ? sit->second : 0.0f;
    ps.cursor = {ps.innerRect.x, ps.innerRect.y - ps.scrollY};
    ps.contentMax = {ps.innerRect.x, ps.innerRect.y};
    ps.isChild = true;
    ps.isPopup = parent->isPopup;

    DrawList* dl = getDrawList();
    dl->addRectFilled({r.x, r.y}, {r.right(), r.bottom()}, theme.bgFrame, theme.rounding);
    if (border) {
        dl->addRect({r.x, r.y}, {r.right(), r.bottom()}, theme.border, theme.rounding, 1.0f);
    }
    dl->pushClipRect(ps.innerRect, true);

    panelStack_.push_back(ps);
    return true;
}

void Context::endChild() {
    if (panelStack_.size() < 2) return;
    endPanel();
}

// ============================================================================
// Layout helpers
// ============================================================================
Vec2 Context::allocItem(Vec2 size, float* outLabelX) {
    PanelState* p = curPanel();
    if (!p) return {0, 0};

    Vec2 pos = p->cursor;
    if (p->sameLinePending) {
        pos.x = p->prevItemMax.x + p->sameLineSpacing;
        pos.y = p->prevItemMin.y;
        p->sameLinePending = false;
    }

    p->prevItemMin = pos;
    p->prevItemMax = {pos.x + size.x, pos.y + size.y};
    p->cursor.x = p->innerRect.x;
    p->cursor.y = std::max(p->cursor.y, pos.y + size.y + theme.itemSpacingY);
    p->contentMax.x = std::max(p->contentMax.x, p->prevItemMax.x);
    p->contentMax.y = std::max(p->contentMax.y, p->prevItemMax.y);
    p->nextItemWidth = 0.0f;

    if (outLabelX) *outLabelX = p->prevItemMax.x + theme.itemSpacingX;
    return pos;
}

void Context::finishItem(uint32_t id, const Rect& r, bool* outHovered, bool* outClicked) {
    const PanelState* p = curPanel();
    const bool clippedOut = p && (r.bottom() < p->innerRect.y || r.y > p->innerRect.bottom());
    const bool hovered = !clippedOut && r.contains(input.mousePos);
    if (hovered) {
        hotId_ = id;
        wantCaptureMouse = true;
    }
    bool clicked = false;
    if (queuedActivateId_ == id) {
        clicked = true;
    } else if (hovered && input.mouseClicked[0]) {
        activeId_ = id;
        clicked = true;
    }

    lastItemId_ = id;
    lastItemHovered_ = hovered;
    for (int i = 0; i < 3; ++i) {
        lastItemClicked_[i] = !clippedOut && hovered && input.mouseClicked[i];
    }

    if (outHovered) *outHovered = hovered;
    if (outClicked) *outClicked = clicked;
}

void Context::sameLine(float offsetX, float spacing) {
    PanelState* p = curPanel();
    if (!p) return;
    p->sameLinePending = true;
    p->sameLineSpacing = (spacing >= 0.0f) ? spacing : theme.itemSpacingX;
    if (offsetX > 0.0f) {
        p->prevItemMax.x = p->innerRect.x + offsetX - p->sameLineSpacing;
    }
}

void Context::separator() {
    PanelState* p = curPanel();
    if (!p) return;
    const Vec2 pos = allocItem({p->innerRect.w, 6.0f});
    getDrawList()->addLine({pos.x, pos.y + 3.0f}, {pos.x + p->innerRect.w, pos.y + 3.0f}, theme.separator, 1.0f);
}

void Context::spacing(float px) {
    PanelState* p = curPanel();
    if (!p) return;
    allocItem({1.0f, std::max(0.0f, px)});
}

void Context::dummy(Vec2 size) {
    allocItem(size);
}

void Context::setNextItemWidth(float w) {
    PanelState* p = curPanel();
    if (p) p->nextItemWidth = w;
}

Vec2 Context::getContentRegionAvail() const {
    const PanelState* p = curPanel();
    if (!p) return {0.0f, 0.0f};
    const float x = p->sameLinePending ? (p->prevItemMax.x + p->sameLineSpacing) : p->cursor.x;
    const float y = p->sameLinePending ? p->prevItemMin.y : p->cursor.y;
    return {std::max(0.0f, p->innerRect.right() - x), std::max(0.0f, p->innerRect.bottom() - y)};
}

Vec2 Context::getCursorScreenPos() const {
    const PanelState* p = curPanel();
    if (!p) return {0.0f, 0.0f};
    return p->sameLinePending ? Vec2(p->prevItemMax.x + p->sameLineSpacing, p->prevItemMin.y) : p->cursor;
}

void Context::setCursorScreenPos(Vec2 pos) {
    PanelState* p = curPanel();
    if (!p) return;
    p->sameLinePending = false;
    p->cursor = pos;
}

DrawList* Context::getDrawList() {
    const PanelState* p = curPanel();
    return (p && p->isPopup) ? &fgDraw : &bgDraw;
}

// ============================================================================
// Text widgets
// ============================================================================
void Context::textUnformatted(const char* txt, const char* textEnd) {
    if (!txt) return;
    const Vec2 sz = atlas.calcTextSize(txt, textEnd);
    const Vec2 pos = allocItem({sz.x, std::max(sz.y, atlas.lineHeight)});
    getDrawList()->addText(pos, theme.text, txt, textEnd);
}

void Context::text(const char* fmt, ...) {
    char buf[1024];
    va_list ap;
    va_start(ap, fmt);
    std::vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    textUnformatted(buf);
}

void Context::textDisabled(const char* fmt, ...) {
    char buf[1024];
    va_list ap;
    va_start(ap, fmt);
    std::vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    const Vec2 sz = atlas.calcTextSize(buf);
    const Vec2 pos = allocItem({sz.x, std::max(sz.y, atlas.lineHeight)});
    getDrawList()->addText(pos, theme.textMuted, buf);
}

void Context::textColored(Color32 col, const char* fmt, ...) {
    char buf[1024];
    va_list ap;
    va_start(ap, fmt);
    std::vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    const Vec2 sz = atlas.calcTextSize(buf);
    const Vec2 pos = allocItem({sz.x, std::max(sz.y, atlas.lineHeight)});
    getDrawList()->addText(pos, col, buf);
}

void Context::textWrapped(const char* fmt, ...) {
    char buf[2048];
    va_list ap;
    va_start(ap, fmt);
    std::vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    const PanelState* p = curPanel();
    const float wrapW = p ? std::max(40.0f, p->innerRect.w) : 200.0f;
    const Vec2 sz = atlas.calcTextSize(buf, nullptr, wrapW);
    const Vec2 pos = allocItem({sz.x, sz.y});
    getDrawList()->addTextWrapped(pos, wrapW, theme.text, buf);
}

void Context::bulletText(const char* fmt, ...) {
    char buf[1024];
    va_list ap;
    va_start(ap, fmt);
    std::vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    const Vec2 sz = atlas.calcTextSize(buf);
    const float indent = 14.0f;
    const Vec2 pos = allocItem({sz.x + indent, std::max(sz.y, atlas.lineHeight)});
    DrawList* dl = getDrawList();
    dl->addCircleFilled({pos.x + 5.0f, pos.y + atlas.lineHeight * 0.5f}, 2.5f, theme.accent, 10);
    dl->addText({pos.x + indent, pos.y}, theme.text, buf);
}

// ============================================================================
// Core interactive widgets
// ============================================================================
bool Context::button(const char* label, Vec2 size) {
    const uint32_t id = makeId(label);
    const std::string textStr = formatLabel(label);
    const Vec2 ts = atlas.calcTextSize(textStr.c_str());
    const float h = (size.y > 0.0f) ? size.y : lineFrameHeight();
    const float w = (size.x > 0.0f) ? size.x : (ts.x + 18.0f);
    const Vec2 pos = allocItem({w, h});
    const Rect r(pos.x, pos.y, w, h);

    bool hovered = false, clicked = false;
    finishItem(id, r, &hovered, &clicked);

    const bool held = (activeId_ == id && input.mouseDown[0]);
    const Color32 bg = held ? theme.bgButtonActive : (hovered ? theme.bgButtonHover : theme.bgButton);
    DrawList* dl = getDrawList();
    dl->addRectFilled({r.x, r.y}, {r.right(), r.bottom()}, bg, theme.rounding);
    dl->addRect({r.x, r.y}, {r.right(), r.bottom()}, theme.border, theme.rounding, 1.0f);
    dl->addText({r.x + (w - ts.x) * 0.5f, r.y + (h - atlas.lineHeight) * 0.5f}, theme.text, textStr.c_str());
    return clicked;
}

bool Context::smallButton(const char* label) {
    const std::string textStr = formatLabel(label);
    const Vec2 ts = atlas.calcTextSize(textStr.c_str());
    return button(label, {ts.x + 12.0f, std::max(18.0f, atlas.lineHeight + 2.0f)});
}

bool Context::iconButton(const char* idStr, int iconSlot, const char* label,
                         bool active, float iconSize) {
    const uint32_t id = makeId(idStr);
    const IconRect& ir = atlas.icon(iconSlot);
    const Vec2 ts = (label && label[0]) ? atlas.calcTextSize(label) : Vec2{0.0f, 0.0f};
    const float h = std::max(lineFrameHeight(), iconSize + 8.0f);
    const float w = (ts.x > 0.0f) ? (iconSize + 18.0f + ts.x) : (iconSize + 10.0f);
    const Vec2 pos = allocItem({w, h});
    const Rect r(pos.x, pos.y, w, h);

    bool hovered = false, clicked = false;
    finishItem(id, r, &hovered, &clicked);

    const Color32 bg = active ? theme.bgButtonActive : (hovered ? theme.bgButtonHover : theme.bgButton);
    DrawList* dl = getDrawList();
    dl->addRectFilled({r.x, r.y}, {r.right(), r.bottom()}, bg, theme.rounding);
    dl->addRect({r.x, r.y}, {r.right(), r.bottom()}, active ? theme.accent : theme.border, theme.rounding, 1.0f);
    const float ix = r.x + (ts.x > 0.0f ? 6.0f : (w - iconSize) * 0.5f);
    const float iy = r.y + (h - iconSize) * 0.5f;
    if (ir.valid) {
        dl->addImage(atlas.gpuTexId, {ix, iy}, {ix + iconSize, iy + iconSize}, ir.uv0, ir.uv1, theme.text);
    }
    if (ts.x > 0.0f) {
        dl->addText({ix + iconSize + 6.0f, r.y + (h - atlas.lineHeight) * 0.5f}, theme.text, label);
    }
    return clicked;
}

bool Context::checkbox(const char* label, bool* v) {
    const uint32_t id = makeId(label);
    const std::string textStr = formatLabel(label);
    const Vec2 ts = atlas.calcTextSize(textStr.c_str());
    const float boxSz = 16.0f;
    const float h = lineFrameHeight();
    const float w = boxSz + (textStr.empty() ? 0.0f : (8.0f + ts.x));
    const Vec2 pos = allocItem({w, h});
    const Rect r(pos.x, pos.y, w, h);

    bool hovered = false, clicked = false;
    finishItem(id, r, &hovered, &clicked);
    if (clicked && v) *v = !(*v);

    const bool val = v ? *v : false;
    const float bx = pos.x;
    const float by = pos.y + (h - boxSz) * 0.5f;
    DrawList* dl = getDrawList();
    dl->addRectFilled({bx, by}, {bx + boxSz, by + boxSz},
                      val ? theme.accent : (hovered ? theme.bgFrameHover : theme.bgFrame), 3.0f);
    dl->addRect({bx, by}, {bx + boxSz, by + boxSz}, val ? theme.accent : theme.border, 3.0f, 1.0f);
    if (val) {
        const Vec2 chk[3] = {
            {bx + 3.5f, by + boxSz * 0.52f},
            {bx + boxSz * 0.42f, by + boxSz - 3.5f},
            {bx + boxSz - 3.0f, by + 3.5f}
        };
        dl->addPolyline(chk, 3, rgba(255, 255, 255, 255), false, 2.0f);
    }
    if (!textStr.empty()) {
        dl->addText({bx + boxSz + 8.0f, pos.y + (h - atlas.lineHeight) * 0.5f}, theme.text, textStr.c_str());
    }
    return clicked;
}

bool Context::selectable(const char* label, bool selected, Vec2 size) {
    const uint32_t id = makeId(label);
    const std::string textStr = formatLabel(label);
    const PanelState* p = curPanel();
    const float h = (size.y > 0.0f) ? size.y : lineFrameHeight();
    const float w = (size.x > 0.0f) ? size.x : (p ? p->innerRect.w : 180.0f);
    const Vec2 pos = allocItem({w, h});
    const Rect r(pos.x, pos.y, w, h);

    bool hovered = false, clicked = false;
    finishItem(id, r, &hovered, &clicked);

    DrawList* dl = getDrawList();
    if (selected || hovered) {
        const Color32 bg = selected ? theme.bgButtonActive : theme.bgHeaderHover;
        dl->addRectFilled({r.x, r.y}, {r.right(), r.bottom()}, bg, 3.0f);
    }
    dl->addText({r.x + 6.0f, r.y + (h - atlas.lineHeight) * 0.5f}, theme.text, textStr.c_str());
    return clicked;
}

bool Context::collapsingHeader(const char* label, bool defaultOpen) {
    const uint32_t id = makeId(label);
    const std::string textStr = formatLabel(label);
    auto it = openMap_.find(id);
    if (it == openMap_.end()) {
        it = openMap_.emplace(id, defaultOpen).first;
    }

    const PanelState* p = curPanel();
    const float w = p ? p->innerRect.w : 220.0f;
    const float h = lineFrameHeight() + 2.0f;
    const Vec2 pos = allocItem({w, h});
    const Rect r(pos.x, pos.y, w, h);

    bool hovered = false, clicked = false;
    finishItem(id, r, &hovered, &clicked);
    if (clicked) it->second = !it->second;

    DrawList* dl = getDrawList();
    dl->addRectFilled({r.x, r.y}, {r.right(), r.bottom()},
                      hovered ? theme.bgHeaderHover : theme.bgHeader, theme.rounding);
    const float cx = r.x + 11.0f;
    const float cy = r.y + h * 0.5f;
    if (it->second) {
        dl->addTriangleFilled({cx - 4.0f, cy - 2.5f}, {cx + 4.0f, cy - 2.5f}, {cx, cy + 3.5f}, theme.text);
    } else {
        dl->addTriangleFilled({cx - 2.5f, cy - 4.0f}, {cx + 3.5f, cy}, {cx - 2.5f, cy + 4.0f}, theme.text);
    }
    dl->addText({r.x + 22.0f, r.y + (h - atlas.lineHeight) * 0.5f}, theme.text, textStr.c_str());
    return it->second;
}

bool Context::treeNode(const char* label, bool defaultOpen) {
    const bool open = collapsingHeader(label, defaultOpen);
    if (open) {
        pushId(label);
        PanelState* p = curPanel();
        if (p) p->cursor.x += 12.0f;
    }
    return open;
}

void Context::treePop() {
    popId();
    PanelState* p = curPanel();
    if (p) p->cursor.x = p->innerRect.x;
}

bool Context::sliderFloat(const char* label, float* v, float vMin, float vMax, const char* fmt) {
    const uint32_t id = makeId(label);
    const std::string textStr = formatLabel(label);
    const float w = defaultItemWidth();
    const float h = lineFrameHeight();
    float labelX = 0.0f;
    const Vec2 pos = allocItem({w, h}, &labelX);
    const Rect r(pos.x, pos.y, w, h);

    bool hovered = false, clicked = false;
    finishItem(id, r, &hovered, &clicked);

    bool changed = false;
    float cur = v ? *v : vMin;
    if (activeId_ == id && input.mouseDown[0] && vMax > vMin) {
        const float t = std::max(0.0f, std::min(1.0f, (input.mousePos.x - r.x - 4.0f) / std::max(1.0f, w - 8.0f)));
        const float next = vMin + (vMax - vMin) * t;
        if (std::fabs(next - cur) > 1e-6f) {
            cur = next;
            if (v) *v = cur;
            changed = true;
        }
    }

    const float frac = (vMax > vMin) ? std::max(0.0f, std::min(1.0f, (cur - vMin) / (vMax - vMin))) : 0.0f;
    DrawList* dl = getDrawList();
    dl->addRectFilled({r.x, r.y}, {r.right(), r.bottom()},
                      hovered ? theme.bgFrameHover : theme.bgFrame, theme.rounding);
    dl->addRect({r.x, r.y}, {r.right(), r.bottom()}, theme.border, theme.rounding, 1.0f);
    const float grabW = 8.0f;
    const float grabX = r.x + 2.0f + (w - grabW - 4.0f) * frac;
    dl->addRectFilled({grabX, r.y + 2.0f}, {grabX + grabW, r.bottom() - 2.0f}, theme.accent, 2.0f);

    char valBuf[64];
    std::snprintf(valBuf, sizeof(valBuf), fmt ? fmt : "%.3f", cur);
    const Vec2 vts = atlas.calcTextSize(valBuf);
    dl->addText({r.x + (w - vts.x) * 0.5f, r.y + (h - atlas.lineHeight) * 0.5f}, theme.text, valBuf);
    if (!textStr.empty()) {
        dl->addText({labelX, r.y + (h - atlas.lineHeight) * 0.5f}, theme.text, textStr.c_str());
    }
    return changed;
}

bool Context::sliderInt(const char* label, int* v, int vMin, int vMax) {
    float fv = v ? static_cast<float>(*v) : static_cast<float>(vMin);
    const uint32_t id = makeId(label);
    const std::string textStr = formatLabel(label);
    const float w = defaultItemWidth();
    const float h = lineFrameHeight();
    float labelX = 0.0f;
    const Vec2 pos = allocItem({w, h}, &labelX);
    const Rect r(pos.x, pos.y, w, h);

    bool hovered = false, clicked = false;
    finishItem(id, r, &hovered, &clicked);

    bool changed = false;
    int cur = v ? *v : vMin;
    if (activeId_ == id && input.mouseDown[0] && vMax > vMin) {
        const float t = std::max(0.0f, std::min(1.0f, (input.mousePos.x - r.x - 4.0f) / std::max(1.0f, w - 8.0f)));
        const int next = vMin + static_cast<int>(std::lround((vMax - vMin) * t));
        if (next != cur) {
            cur = next;
            if (v) *v = cur;
            changed = true;
        }
    }
    fv = static_cast<float>(cur);
    const float frac = (vMax > vMin) ? std::max(0.0f, std::min(1.0f, (fv - vMin) / static_cast<float>(vMax - vMin))) : 0.0f;
    DrawList* dl = getDrawList();
    dl->addRectFilled({r.x, r.y}, {r.right(), r.bottom()},
                      hovered ? theme.bgFrameHover : theme.bgFrame, theme.rounding);
    dl->addRect({r.x, r.y}, {r.right(), r.bottom()}, theme.border, theme.rounding, 1.0f);
    const float grabW = 8.0f;
    const float grabX = r.x + 2.0f + (w - grabW - 4.0f) * frac;
    dl->addRectFilled({grabX, r.y + 2.0f}, {grabX + grabW, r.bottom() - 2.0f}, theme.accent, 2.0f);

    char valBuf[32];
    std::snprintf(valBuf, sizeof(valBuf), "%d", cur);
    const Vec2 vts = atlas.calcTextSize(valBuf);
    dl->addText({r.x + (w - vts.x) * 0.5f, r.y + (h - atlas.lineHeight) * 0.5f}, theme.text, valBuf);
    if (!textStr.empty()) {
        dl->addText({labelX, r.y + (h - atlas.lineHeight) * 0.5f}, theme.text, textStr.c_str());
    }
    return changed;
}

void Context::drawInputTextBox(uint32_t id, const Rect& box, std::string& str, bool* committed) {
    bool hovered = false, clicked = false;
    finishItem(id, box, &hovered, &clicked);
    if (clicked) {
        editId_ = id;
        editBuf_ = str;
        editCursor_ = editBuf_.size();
        focusedId_ = id;
    }

    const bool editing = (editId_ == id);
    if (editing) {
        wantCaptureKeyboard = true;
        if (!input.inputChars.empty()) {
            editBuf_.insert(editCursor_, input.inputChars);
            editCursor_ += input.inputChars.size();
        }
        if (input.keysPressed[static_cast<int>(Key::Backspace)] && editCursor_ > 0) {
            editBuf_.erase(editCursor_ - 1, 1);
            --editCursor_;
        }
        if (input.keysPressed[static_cast<int>(Key::Delete)] && editCursor_ < editBuf_.size()) {
            editBuf_.erase(editCursor_, 1);
        }
        if (input.keysPressed[static_cast<int>(Key::Left)] && editCursor_ > 0) --editCursor_;
        if (input.keysPressed[static_cast<int>(Key::Right)] && editCursor_ < editBuf_.size()) ++editCursor_;
        if (input.keysPressed[static_cast<int>(Key::Home)]) editCursor_ = 0;
        if (input.keysPressed[static_cast<int>(Key::End)]) editCursor_ = editBuf_.size();

        if (input.ctrl && input.keysPressed[static_cast<int>(Key::C)] && input.setClipboard) {
            input.setClipboard(input.clipboardUser, editBuf_.c_str());
        }
        if (input.ctrl && input.keysPressed[static_cast<int>(Key::V)] && input.getClipboard) {
            const std::string clip = input.getClipboard(input.clipboardUser);
            editBuf_.insert(editCursor_, clip);
            editCursor_ += clip.size();
        }

        if (input.keysPressed[static_cast<int>(Key::Enter)] ||
            (input.mouseClicked[0] && !hovered)) {
            str = editBuf_;
            editId_ = 0;
            if (committed) *committed = true;
        } else if (input.keysPressed[static_cast<int>(Key::Escape)]) {
            editId_ = 0;
        }
    }

    const std::string& disp = (editId_ == id) ? editBuf_ : str;
    DrawList* dl = getDrawList();
    dl->addRectFilled({box.x, box.y}, {box.right(), box.bottom()},
                      hovered ? theme.bgFrameHover : theme.bgFrame, theme.rounding);
    dl->addRect({box.x, box.y}, {box.right(), box.bottom()},
                editing ? theme.accent : theme.border, theme.rounding, 1.0f);
    dl->pushClipRect({box.x + 4.0f, box.y, std::max(1.0f, box.w - 8.0f), box.h}, true);
    dl->addText({box.x + 6.0f, box.y + (box.h - atlas.lineHeight) * 0.5f}, theme.text, disp.c_str());
    if (editing) {
        const std::string prefix = disp.substr(0, std::min(editCursor_, disp.size()));
        const Vec2 ps = atlas.calcTextSize(prefix.c_str());
        const float cx = box.x + 6.0f + ps.x;
        dl->addLine({cx, box.y + 3.0f}, {cx, box.bottom() - 3.0f}, theme.accent, 1.5f);
    }
    dl->popClipRect();
}

bool Context::inputText(const char* label, char* buf, size_t bufSize) {
    if (!buf || bufSize == 0) return false;
    const uint32_t id = makeId(label);
    const std::string textStr = formatLabel(label);
    const float w = defaultItemWidth();
    const float h = lineFrameHeight();
    float labelX = 0.0f;
    const Vec2 pos = allocItem({w, h}, &labelX);
    std::string tmp(buf);
    bool committed = false;
    drawInputTextBox(id, {pos.x, pos.y, w, h}, tmp, &committed);
    if (committed) {
        std::snprintf(buf, bufSize, "%s", tmp.c_str());
    }
    if (!textStr.empty()) {
        getDrawList()->addText({labelX, pos.y + (h - atlas.lineHeight) * 0.5f}, theme.text, textStr.c_str());
    }
    return committed;
}

bool Context::inputFloat(const char* label, float* v, float step, const char* fmt) {
    double dv = v ? static_cast<double>(*v) : 0.0;
    const bool ch = inputDouble(label, &dv, static_cast<double>(step), fmt ? fmt : "%.4g");
    if (ch && v && std::isfinite(dv)) *v = static_cast<float>(dv);
    return ch;
}

bool Context::inputDouble(const char* label, double* v, double step, const char* fmt) {
    const uint32_t id = makeId(label);
    const std::string textStr = formatLabel(label);
    const float w = defaultItemWidth();
    const float h = lineFrameHeight();
    float labelX = 0.0f;
    const Vec2 pos = allocItem({w, h}, &labelX);

    const float btnW = (step > 0.0) ? h : 0.0f;
    const float boxW = std::max(30.0f, w - btnW * 2.0f - (step > 0.0 ? 4.0f : 0.0f));
    char numBuf[64];
    std::snprintf(numBuf, sizeof(numBuf), fmt ? fmt : "%.4g", v ? *v : 0.0);
    std::string tmp(numBuf);
    bool committed = false;
    drawInputTextBox(id, {pos.x, pos.y, boxW, h}, tmp, &committed);
    bool changed = false;
    if (committed && v) {
        char* endp = nullptr;
        const double parsed = std::strtod(tmp.c_str(), &endp);
        if (endp != tmp.c_str() && std::isfinite(parsed)) {
            *v = parsed;
            changed = true;
        }
    }
    if (step > 0.0 && v) {
        const Rect rm(pos.x + boxW + 2.0f, pos.y, btnW, h);
        const Rect rp(pos.x + boxW + 4.0f + btnW, pos.y, btnW, h);
        bool hm = false, cm = false, hp = false, cp = false;
        finishItem(id ^ 0x101u, rm, &hm, &cm);
        finishItem(id ^ 0x202u, rp, &hp, &cp);
        DrawList* dl = getDrawList();
        dl->addRectFilled({rm.x, rm.y}, {rm.right(), rm.bottom()}, hm ? theme.bgButtonHover : theme.bgButton, 3.0f);
        dl->addText({rm.x + btnW * 0.3f, rm.y + (h - atlas.lineHeight) * 0.5f}, theme.text, "-");
        dl->addRectFilled({rp.x, rp.y}, {rp.right(), rp.bottom()}, hp ? theme.bgButtonHover : theme.bgButton, 3.0f);
        dl->addText({rp.x + btnW * 0.3f, rp.y + (h - atlas.lineHeight) * 0.5f}, theme.text, "+");
        if (cm) { *v -= step; changed = true; }
        if (cp) { *v += step; changed = true; }
    }
    if (!textStr.empty()) {
        getDrawList()->addText({labelX, pos.y + (h - atlas.lineHeight) * 0.5f}, theme.text, textStr.c_str());
    }
    return changed;
}

bool Context::combo(const char* label, int* currentItem, const char* const items[], int itemsCount) {
    if (!items || itemsCount <= 0) return false;
    const uint32_t id = makeId(label);
    const std::string textStr = formatLabel(label);
    const float w = defaultItemWidth();
    const float h = lineFrameHeight();
    float labelX = 0.0f;
    const Vec2 pos = allocItem({w, h}, &labelX);
    const Rect r(pos.x, pos.y, w, h);

    bool hovered = false, clicked = false;
    finishItem(id, r, &hovered, &clicked);
    if (clicked) {
        openComboId_ = (openComboId_ == id) ? 0 : id;
        openComboRect_ = r;
    }

    int cur = currentItem ? *currentItem : 0;
    if (cur < 0 || cur >= itemsCount) cur = 0;

    DrawList* dl = getDrawList();
    dl->addRectFilled({r.x, r.y}, {r.right(), r.bottom()},
                      hovered ? theme.bgFrameHover : theme.bgFrame, theme.rounding);
    dl->addRect({r.x, r.y}, {r.right(), r.bottom()}, theme.border, theme.rounding, 1.0f);
    dl->addText({r.x + 6.0f, r.y + (h - atlas.lineHeight) * 0.5f}, theme.text, items[cur]);
    const float ax = r.right() - 12.0f;
    const float ay = r.y + h * 0.5f;
    dl->addTriangleFilled({ax - 4.0f, ay - 2.0f}, {ax + 4.0f, ay - 2.0f}, {ax, ay + 3.0f}, theme.text);
    if (!textStr.empty()) {
        dl->addText({labelX, r.y + (h - atlas.lineHeight) * 0.5f}, theme.text, textStr.c_str());
    }

    bool changed = false;
    if (openComboId_ == id) {
        const float itemH = lineFrameHeight();
        const float popH = itemH * itemsCount + 8.0f;
        const Rect popR(r.x, r.bottom() + 2.0f, w, popH);
        fgDraw.addRectFilled({popR.x, popR.y}, {popR.right(), popR.bottom()}, theme.popupBg, theme.rounding);
        fgDraw.addRect({popR.x, popR.y}, {popR.right(), popR.bottom()}, theme.border, theme.rounding, 1.0f);
        if (popR.contains(input.mousePos)) wantCaptureMouse = true;
        for (int i = 0; i < itemsCount; ++i) {
            const Rect ir(popR.x + 4.0f, popR.y + 4.0f + i * itemH, w - 8.0f, itemH);
            const bool ih = ir.contains(input.mousePos);
            if (ih || i == cur) {
                fgDraw.addRectFilled({ir.x, ir.y}, {ir.right(), ir.bottom()},
                                     ih ? theme.bgButtonActive : theme.bgHeader, 3.0f);
            }
            fgDraw.addText({ir.x + 6.0f, ir.y + (itemH - atlas.lineHeight) * 0.5f}, theme.text, items[i]);
            if (ih && input.mouseClicked[0]) {
                if (currentItem && *currentItem != i) {
                    *currentItem = i;
                    changed = true;
                }
                openComboId_ = 0;
            }
        }
    }
    return changed;
}

bool Context::colorEdit3(const char* label, float colRGB[3]) {
    if (!colRGB) return false;
    const uint32_t id = makeId(label);
    const std::string textStr = formatLabel(label);
    const float h = lineFrameHeight();
    const float swatchW = 28.0f;
    float labelX = 0.0f;
    const Vec2 pos = allocItem({swatchW, h}, &labelX);
    const Rect r(pos.x, pos.y, swatchW, h);

    bool hovered = false, clicked = false;
    finishItem(id, r, &hovered, &clicked);
    const Color32 c32 = rgbaF(colRGB[0], colRGB[1], colRGB[2], 1.0f);
    DrawList* dl = getDrawList();
    dl->addRectFilled({r.x, r.y}, {r.right(), r.bottom()}, c32, 3.0f);
    dl->addRect({r.x, r.y}, {r.right(), r.bottom()}, hovered ? theme.accent : theme.border, 3.0f, 1.0f);
    if (!textStr.empty()) {
        dl->addText({labelX, r.y + (h - atlas.lineHeight) * 0.5f}, theme.text, textStr.c_str());
    }
    return clicked;
}

// ============================================================================
// Menus, Popups, Tooltips
// ============================================================================
bool Context::beginMenuBar(const Rect& barRect) {
    menuBarActive_ = beginPanel("##MenuBar", barRect, true, false);
    if (menuBarActive_) {
        PanelState* p = curPanel();
        if (p) {
            p->cursor = {barRect.x + 6.0f, barRect.y + (barRect.h - lineFrameHeight()) * 0.5f};
        }
    }
    return menuBarActive_;
}

void Context::endMenuBar() {
    if (menuBarActive_) {
        endPanel();
        menuBarActive_ = false;
    }
}

bool Context::beginMenu(const char* label) {
    const uint32_t id = makeId(label);
    const std::string textStr = formatLabel(label);
    const Vec2 ts = atlas.calcTextSize(textStr.c_str());
    const float h = lineFrameHeight();
    const float w = ts.x + 16.0f;
    const Vec2 pos = allocItem({w, h});
    const Rect r(pos.x, pos.y, w, h);
    if (menuBarActive_) sameLine(0.0f, 4.0f);

    bool hovered = false, clicked = false;
    finishItem(id, r, &hovered, &clicked);
    if (clicked) {
        openMenuId_ = (openMenuId_ == id) ? 0 : id;
        openMenuRect_ = r;
    } else if (openMenuId_ != 0 && openMenuId_ != id && hovered && menuBarActive_) {
        openMenuId_ = id;
        openMenuRect_ = r;
    }

    const bool open = (openMenuId_ == id);
    if (open || hovered) {
        getDrawList()->addRectFilled({r.x, r.y}, {r.right(), r.bottom()},
                                     open ? theme.bgButtonActive : theme.bgHeaderHover, 3.0f);
    }
    getDrawList()->addText({r.x + 8.0f, r.y + (h - atlas.lineHeight) * 0.5f}, theme.text, textStr.c_str());

    if (open) {
        const Rect popR(r.x, r.bottom() + 2.0f, 220.0f, 240.0f);
        PanelState ps{};
        ps.id = id ^ 0x9E3779B9u;
        ps.bounds = popR;
        ps.innerRect = {popR.x + 4.0f, popR.y + 4.0f, popR.w - 8.0f, popR.h - 8.0f};
        ps.cursor = {ps.innerRect.x, ps.innerRect.y};
        ps.contentMax = ps.cursor;
        ps.isPopup = true;
        fgDraw.addRectFilled({popR.x, popR.y}, {popR.right(), popR.bottom()}, theme.popupBg, theme.rounding);
        fgDraw.addRect({popR.x, popR.y}, {popR.right(), popR.bottom()}, theme.border, theme.rounding, 1.0f);
        fgDraw.pushClipRect(ps.innerRect, true);
        if (popR.contains(input.mousePos)) wantCaptureMouse = true;
        panelStack_.push_back(ps);
        inMenuPopup_ = true;
        pushId(label);
    }
    return open;
}

void Context::endMenu() {
    if (inMenuPopup_) {
        popId();
        endPanel();
        inMenuPopup_ = false;
    }
}

bool Context::menuItem(const char* label, const char* shortcut, bool selected, bool enabled) {
    const uint32_t id = makeId(label);
    const std::string textStr = formatLabel(label);
    const PanelState* p = curPanel();
    const float w = p ? p->innerRect.w : 200.0f;
    const float h = lineFrameHeight();
    const Vec2 pos = allocItem({w, h});
    const Rect r(pos.x, pos.y, w, h);

    bool hovered = false, clicked = false;
    finishItem(id, r, &hovered, &clicked);
    if (!enabled) clicked = false;

    DrawList* dl = getDrawList();
    if (hovered && enabled) {
        dl->addRectFilled({r.x, r.y}, {r.right(), r.bottom()}, theme.bgButtonActive, 3.0f);
    }
    const Color32 txtCol = enabled ? theme.text : theme.textMuted;
    if (selected) {
        dl->addCircleFilled({r.x + 8.0f, r.y + h * 0.5f}, 3.0f, theme.accent, 10);
    }
    dl->addText({r.x + 18.0f, r.y + (h - atlas.lineHeight) * 0.5f}, txtCol, textStr.c_str());
    if (shortcut && shortcut[0]) {
        const Vec2 ss = atlas.calcTextSize(shortcut);
        dl->addText({r.right() - ss.x - 6.0f, r.y + (h - atlas.lineHeight) * 0.5f}, theme.textMuted, shortcut);
    }
    if (clicked) openMenuId_ = 0;
    return clicked;
}

void Context::openPopup(const char* idStr) {
    openPopupId_ = makeId(idStr);
    openPopupPos_ = input.mousePos;
}

bool Context::beginPopup(const char* idStr, Vec2 size) {
    const uint32_t id = makeId(idStr);
    if (openPopupId_ != id) return false;
    const float w = (size.x > 0.0f) ? size.x : 220.0f;
    const float h = (size.y > 0.0f) ? size.y : 180.0f;
    const Rect popR(openPopupPos_.x, openPopupPos_.y, w, h);
    PanelState ps{};
    ps.id = id;
    ps.bounds = popR;
    ps.innerRect = {popR.x + 6.0f, popR.y + 6.0f, popR.w - 12.0f, popR.h - 12.0f};
    ps.cursor = {ps.innerRect.x, ps.innerRect.y};
    ps.contentMax = ps.cursor;
    ps.isPopup = true;
    fgDraw.addRectFilled({popR.x, popR.y}, {popR.right(), popR.bottom()}, theme.popupBg, theme.rounding);
    fgDraw.addRect({popR.x, popR.y}, {popR.right(), popR.bottom()}, theme.border, theme.rounding, 1.0f);
    fgDraw.pushClipRect(ps.innerRect, true);
    if (popR.contains(input.mousePos)) wantCaptureMouse = true;
    panelStack_.push_back(ps);
    pushId(idStr);
    return true;
}

void Context::endPopup() {
    popId();
    endPanel();
}

void Context::plotLines(const char* label, const float* values, int count,
                        float scaleMin, float scaleMax, float height) {
    const float h = (height > 16.0f) ? height : 60.0f;
    const float w = defaultItemWidth();
    const Vec2 pos = allocItem({w, h});
    const Rect r(pos.x, pos.y, w, h);
    DrawList* dl = getDrawList();
    dl->addRectFilled({r.x, r.y}, {r.right(), r.bottom()}, theme.bgFrame, theme.rounding);
    dl->addRect({r.x, r.y}, {r.right(), r.bottom()}, theme.border, theme.rounding, 1.0f);

    if (values && count >= 2) {
        float lo = scaleMin, hi = scaleMax;
        if (lo >= hi) {
            lo = 1e30f; hi = -1e30f;
            for (int i = 0; i < count; ++i) {
                if (std::isfinite(values[i])) {
                    if (values[i] < lo) lo = values[i];
                    if (values[i] > hi) hi = values[i];
                }
            }
            if (lo > hi) { lo = 0.0f; hi = 1.0f; }
            if (hi - lo < 1e-6f) { lo -= 0.5f; hi += 0.5f; }
        }
        std::vector<Vec2> pts;
        pts.reserve(static_cast<size_t>(count));
        const float pad = 4.0f;
        const float pw = std::max(1.0f, r.w - 2.0f * pad);
        const float ph = std::max(1.0f, r.h - 2.0f * pad);
        for (int i = 0; i < count; ++i) {
            const float fx = static_cast<float>(i) / static_cast<float>(count - 1);
            const float v = std::isfinite(values[i]) ? values[i] : lo;
            float fy = (v - lo) / (hi - lo);
            if (fy < 0.0f) fy = 0.0f;
            if (fy > 1.0f) fy = 1.0f;
            pts.push_back({r.x + pad + fx * pw, r.bottom() - pad - fy * ph});
        }
        dl->addPolyline(pts.data(), static_cast<int>(pts.size()), theme.accent, false, 1.5f);
    }
    const std::string lbl = formatLabel(label);
    if (!lbl.empty()) {
        dl->addText({r.x + 6.0f, r.y + 3.0f}, theme.textMuted, lbl.c_str(), nullptr, 0.88f);
    }
}

void Context::closeCurrentPopup() {
    openPopupId_ = 0;
}

void Context::setTooltip(const char* fmt, ...) {
    char buf[512];
    va_list ap;
    va_start(ap, fmt);
    std::vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    pendingTooltip_ = buf;
}

// ============================================================================
// Tables
// ============================================================================
bool Context::beginTable(const char* id, int columns, bool border) {
    if (columns <= 0) return false;
    PanelState* p = curPanel();
    if (!p) return false;
    table_ = TableState{};
    table_.active = true;
    table_.border = border;
    table_.cols.resize(static_cast<size_t>(columns));
    table_.bounds = {p->cursor.x, p->cursor.y, p->innerRect.w, 0.0f};
    table_.rowStartY = p->cursor.y;
    table_.rowMaxY = p->cursor.y;
    pushId(id);
    return true;
}

void Context::tableSetupColumn(const char* label, float initWidth) {
    if (!table_.active) return;
    for (auto& c : table_.cols) {
        if (c.name.empty()) {
            c.name = label ? label : "";
            c.width = initWidth;
            break;
        }
    }
}

void Context::tableHeadersRow() {
    if (!table_.active) return;
    tableNextRow();
    for (int i = 0; i < static_cast<int>(table_.cols.size()); ++i) {
        if (tableNextColumn()) {
            textDisabled("%s", table_.cols[static_cast<size_t>(i)].name.c_str());
        }
    }
}

void Context::tableNextRow() {
    if (!table_.active) return;
    PanelState* p = curPanel();
    if (!p) return;

    // Recompute column widths
    float fixedSum = 0.0f;
    int flexCount = 0;
    for (const auto& c : table_.cols) {
        if (c.width > 0.0f) fixedSum += c.width;
        else ++flexCount;
    }
    const float rem = std::max(40.0f, table_.bounds.w - fixedSum);
    const float flexW = (flexCount > 0) ? (rem / flexCount) : 80.0f;
    for (auto& c : table_.cols) {
        c.computedWidth = (c.width > 0.0f) ? c.width : flexW;
    }

    if (table_.rowIdx >= 0) {
        table_.rowStartY = std::max(table_.rowMaxY + 2.0f, p->cursor.y);
    }
    ++table_.rowIdx;
    table_.colIdx = -1;
    table_.rowMaxY = table_.rowStartY + lineFrameHeight();
    p->cursor = {table_.bounds.x, table_.rowStartY};
    if (table_.border) {
        getDrawList()->addLine({table_.bounds.x, table_.rowStartY - 1.0f},
                               {table_.bounds.right(), table_.rowStartY - 1.0f}, theme.separator, 1.0f);
    }
}

bool Context::tableNextColumn() {
    if (!table_.active) return false;
    PanelState* p = curPanel();
    if (!p) return false;
    table_.rowMaxY = std::max(table_.rowMaxY, p->cursor.y);
    ++table_.colIdx;
    if (table_.colIdx >= static_cast<int>(table_.cols.size())) return false;
    float x = table_.bounds.x;
    for (int i = 0; i < table_.colIdx; ++i) {
        x += table_.cols[static_cast<size_t>(i)].computedWidth;
    }
    p->cursor = {x + 4.0f, table_.rowStartY};
    p->sameLinePending = false;
    return true;
}

void Context::endTable() {
    if (!table_.active) return;
    PanelState* p = curPanel();
    if (p) {
        p->cursor = {p->innerRect.x, std::max(p->cursor.y, table_.rowMaxY + 4.0f)};
        p->contentMax.y = std::max(p->contentMax.y, p->cursor.y);
    }
    table_.active = false;
    popId();
}

void Context::queueActivateItem(uint32_t id) {
    queuedActivateId_ = id;
}

} // namespace aerosui
