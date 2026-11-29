#ifndef AEROS_UI_WIDGETS_H
#define AEROS_UI_WIDGETS_H
// =====================================================
// AeroUI — инженерные виджеты и векторные иконки в стиле ParaView.
//
// Все иконки рисуются процедурно векторными примитивами (без внешних PNG и
// без нестандартных юникод-глифов), поэтому чётко масштабируются при любом
// uiScale и проходят проверку покрытия шрифта (ui_glyphs).
// =====================================================

#include <imgui.h>
#include <glm/glm.hpp>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

#include "aero_ui_theme.h"
#include "ui_png_icons.h"

namespace aeroui {

enum class IconKind {
    Eye = 0,
    Play,
    Pause,
    Step,
    Reset,
    Apply,
    Open,
    Camera,
    Theme,
    Split,
    Mesh,
    Solver,
    Slice,
    Streamlines,
    Particles,
    Vortex,
    Forces,
    Spreadsheet
};

inline ImU32 toU32(const ImVec4& c, float alphaMul = 1.0f) {
    ImVec4 v = c;
    v.w *= alphaMul;
    return ImGui::ColorConvertFloat4ToU32(v);
}

inline int pngIconSlot(IconKind kind, bool activeFlag) {
    if (kind == IconKind::Eye && !activeFlag) return kUiPngEyeOffSlot;
    const int idx = (int)kind;
    if (idx < 0 || idx >= kUiPngEyeOffSlot) return 0;
    return idx;
}

inline bool ensurePngIconRect(int slot, ImFontAtlasRect* outRect, ImTextureRef* outTexRef) {
    if (slot < 0 || slot >= kUiPngIconCount || !outRect || !outTexRef) return false;
    if (!ImGui::GetCurrentContext()) return false;
    ImGuiIO& io = ImGui::GetIO();
    if ((io.BackendFlags & ImGuiBackendFlags_RendererHasTextures) == 0) return false;
    ImFontAtlas* atlas = io.Fonts;
    if (!atlas || !atlas->RendererHasTextures || !atlas->TexData || !atlas->TexData->Pixels) return false;

    static ImFontAtlas* s_boundAtlas = nullptr;
    static ImFontAtlasRectId s_rectIds[kUiPngIconCount];
    static bool s_rectInited = false;
    if (!s_rectInited || s_boundAtlas != atlas) {
        for (int i = 0; i < kUiPngIconCount; ++i) s_rectIds[i] = ImFontAtlasRectId_Invalid;
        s_boundAtlas = atlas;
        s_rectInited = true;
    }

    ImFontAtlasRect r{};
    if (s_rectIds[slot] == ImFontAtlasRectId_Invalid || !atlas->GetCustomRect(s_rectIds[slot], &r)) {
        const ImFontAtlasRectId newId = atlas->AddCustomRect(kUiPngIconSize, kUiPngIconSize, &r);
        if (newId == ImFontAtlasRectId_Invalid) return false;
        s_rectIds[slot] = newId;
        ImTextureData* tex = atlas->TexData;
        if (!tex || !tex->Pixels) return false;
        if (!atlas->GetCustomRect(newId, &r)) return false;
        const unsigned char* src = kUiPngIconsAlpha[slot];
        if (tex->Format == ImTextureFormat_RGBA32 && tex->BytesPerPixel == 4) {
            for (int row = 0; row < kUiPngIconSize; ++row) {
                unsigned char* dst = (unsigned char*)tex->GetPixelsAt(r.x, r.y + row);
                for (int colIdx = 0; colIdx < kUiPngIconSize; ++colIdx) {
                    const unsigned char a = src[row * kUiPngIconSize + colIdx];
                    dst[colIdx * 4 + 0] = 255;
                    dst[colIdx * 4 + 1] = 255;
                    dst[colIdx * 4 + 2] = 255;
                    dst[colIdx * 4 + 3] = a;
                }
            }
        } else if (tex->Format == ImTextureFormat_Alpha8 && tex->BytesPerPixel == 1) {
            for (int row = 0; row < kUiPngIconSize; ++row) {
                unsigned char* dst = (unsigned char*)tex->GetPixelsAt(r.x, r.y + row);
                std::memcpy(dst, src + row * kUiPngIconSize, kUiPngIconSize);
            }
        } else {
            return false;
        }
    }

    *outRect = r;
    *outTexRef = atlas->TexRef;
    return true;
}

inline void drawVectorIcon(ImDrawList* dl, IconKind kind, const ImVec2& center,
                           float r, ImU32 col, bool activeFlag = true) {
    if (!dl || r < 2.0f) return;
    ImFontAtlasRect iconRect{};
    ImTextureRef iconTex;
    if (ensurePngIconRect(pngIconSlot(kind, activeFlag), &iconRect, &iconTex)) {
        const float half = r * 1.18f;
        dl->AddImage(iconTex,
                     ImVec2(center.x - half, center.y - half),
                     ImVec2(center.x + half, center.y + half),
                     iconRect.uv0, iconRect.uv1, col);
        return;
    }
    const float x = center.x;
    const float y = center.y;
    switch (kind) {
        case IconKind::Eye: {
            const float w = r * 1.15f;
            const float h = r * 0.62f;
            dl->AddQuad(ImVec2(x - w, y), ImVec2(x, y - h),
                        ImVec2(x + w, y), ImVec2(x, y + h), col, 1.4f);
            if (activeFlag) {
                dl->AddCircleFilled(center, r * 0.34f, col, 12);
            } else {
                dl->AddLine(ImVec2(x - r * 0.85f, y + r * 0.65f),
                            ImVec2(x + r * 0.85f, y - r * 0.65f), col, 1.5f);
            }
            break;
        }
        case IconKind::Play: {
            dl->AddTriangleFilled(ImVec2(x - r * 0.45f, y - r * 0.68f),
                                  ImVec2(x - r * 0.45f, y + r * 0.68f),
                                  ImVec2(x + r * 0.72f, y), col);
            break;
        }
        case IconKind::Pause: {
            const float bw = r * 0.28f;
            const float bh = r * 0.65f;
            dl->AddRectFilled(ImVec2(x - r * 0.52f, y - bh), ImVec2(x - r * 0.52f + bw, y + bh), col);
            dl->AddRectFilled(ImVec2(x + r * 0.24f, y - bh), ImVec2(x + r * 0.24f + bw, y + bh), col);
            break;
        }
        case IconKind::Step: {
            dl->AddTriangleFilled(ImVec2(x - r * 0.62f, y - r * 0.62f),
                                  ImVec2(x - r * 0.62f, y + r * 0.62f),
                                  ImVec2(x + r * 0.26f, y), col);
            dl->AddRectFilled(ImVec2(x + r * 0.35f, y - r * 0.62f),
                              ImVec2(x + r * 0.62f, y + r * 0.62f), col);
            break;
        }
        case IconKind::Reset: {
            dl->PathClear();
            dl->PathArcTo(center, r * 0.65f, 0.4f, 5.3f, 16);
            dl->PathStroke(col, 0, 1.5f);
            dl->AddTriangleFilled(ImVec2(x + r * 0.25f, y - r * 0.85f),
                                  ImVec2(x + r * 0.78f, y - r * 0.45f),
                                  ImVec2(x + r * 0.22f, y - r * 0.25f), col);
            break;
        }
        case IconKind::Apply: {
            dl->AddLine(ImVec2(x - r * 0.65f, y + r * 0.05f),
                        ImVec2(x - r * 0.15f, y + r * 0.58f), col, 2.0f);
            dl->AddLine(ImVec2(x - r * 0.15f, y + r * 0.58f),
                        ImVec2(x + r * 0.72f, y - r * 0.52f), col, 2.0f);
            break;
        }
        case IconKind::Open: {
            dl->AddRect(ImVec2(x - r * 0.8f, y - r * 0.5f),
                        ImVec2(x + r * 0.8f, y + r * 0.65f), col, 1.0f, 0, 1.4f);
            dl->AddLine(ImVec2(x - r * 0.8f, y - r * 0.2f),
                        ImVec2(x - r * 0.2f, y - r * 0.2f), col, 1.4f);
            dl->AddLine(ImVec2(x - r * 0.2f, y - r * 0.2f),
                        ImVec2(x, y - r * 0.5f), col, 1.4f);
            break;
        }
        case IconKind::Camera: {
            dl->AddRect(ImVec2(x - r * 0.8f, y - r * 0.5f),
                        ImVec2(x + r * 0.8f, y + r * 0.6f), col, 1.5f, 0, 1.4f);
            dl->AddCircle(ImVec2(x, y + r * 0.06f), r * 0.30f, col, 12, 1.3f);
            break;
        }
        case IconKind::Theme: {
            dl->AddCircle(center, r * 0.68f, col, 16, 1.4f);
            dl->PathClear();
            dl->PathArcTo(center, r * 0.62f, -1.57f, 1.57f, 12);
            dl->PathFillConvex(col);
            break;
        }
        case IconKind::Split: {
            dl->AddRect(ImVec2(x - r * 0.8f, y - r * 0.65f),
                        ImVec2(x + r * 0.8f, y + r * 0.65f), col, 1.0f, 0, 1.3f);
            dl->AddLine(ImVec2(x, y - r * 0.65f), ImVec2(x, y + r * 0.65f), col, 1.3f);
            break;
        }
        case IconKind::Mesh: {
            dl->AddRect(ImVec2(x - r * 0.72f, y - r * 0.72f),
                        ImVec2(x + r * 0.72f, y + r * 0.72f), col, 0.0f, 0, 1.2f);
            dl->AddLine(ImVec2(x - r * 0.24f, y - r * 0.72f), ImVec2(x - r * 0.24f, y + r * 0.72f), col, 1.0f);
            dl->AddLine(ImVec2(x + r * 0.24f, y - r * 0.72f), ImVec2(x + r * 0.24f, y + r * 0.72f), col, 1.0f);
            dl->AddLine(ImVec2(x - r * 0.72f, y), ImVec2(x + r * 0.72f, y), col, 1.0f);
            break;
        }
        case IconKind::Solver: {
            dl->AddCircle(center, r * 0.68f, col, 6, 1.4f);
            dl->AddCircleFilled(center, r * 0.24f, col, 8);
            break;
        }
        case IconKind::Slice: {
            dl->AddQuad(ImVec2(x - r * 0.75f, y + r * 0.3f), ImVec2(x - r * 0.2f, y - r * 0.7f),
                        ImVec2(x + r * 0.75f, y - r * 0.3f), ImVec2(x + r * 0.2f, y + r * 0.7f), col, 1.4f);
            break;
        }
        case IconKind::Streamlines: {
            dl->AddBezierCubic(ImVec2(x - r * 0.8f, y - r * 0.35f),
                               ImVec2(x - r * 0.2f, y - r * 0.85f),
                               ImVec2(x + r * 0.2f, y + r * 0.35f),
                               ImVec2(x + r * 0.8f, y - r * 0.25f), col, 1.4f);
            dl->AddBezierCubic(ImVec2(x - r * 0.8f, y + r * 0.35f),
                               ImVec2(x - r * 0.2f, y - r * 0.15f),
                               ImVec2(x + r * 0.2f, y + r * 0.85f),
                               ImVec2(x + r * 0.8f, y + r * 0.35f), col, 1.4f);
            break;
        }
        case IconKind::Particles: {
            dl->AddCircleFilled(ImVec2(x - r * 0.45f, y - r * 0.35f), r * 0.18f, col);
            dl->AddCircleFilled(ImVec2(x + r * 0.42f, y - r * 0.10f), r * 0.20f, col);
            dl->AddCircleFilled(ImVec2(x - r * 0.10f, y + r * 0.45f), r * 0.16f, col);
            break;
        }
        case IconKind::Vortex: {
            dl->PathClear();
            for (int i = 0; i <= 16; ++i) {
                float a = i * 0.45f;
                float rr = r * (0.12f + 0.045f * i);
                dl->PathLineTo(ImVec2(x + std::cos(a) * rr, y + std::sin(a) * rr));
            }
            dl->PathStroke(col, 0, 1.3f);
            break;
        }
        case IconKind::Forces: {
            dl->AddLine(ImVec2(x - r * 0.6f, y + r * 0.5f), ImVec2(x + r * 0.5f, y - r * 0.5f), col, 1.6f);
            dl->AddTriangleFilled(ImVec2(x + r * 0.65f, y - r * 0.65f),
                                  ImVec2(x + r * 0.10f, y - r * 0.55f),
                                  ImVec2(x + r * 0.55f, y - r * 0.10f), col);
            break;
        }
        case IconKind::Spreadsheet: {
            dl->AddRect(ImVec2(x - r * 0.78f, y - r * 0.65f),
                        ImVec2(x + r * 0.78f, y + r * 0.65f), col, 1.0f, 0, 1.3f);
            dl->AddLine(ImVec2(x - r * 0.78f, y - r * 0.20f), ImVec2(x + r * 0.78f, y - r * 0.20f), col, 1.2f);
            dl->AddLine(ImVec2(x - r * 0.15f, y - r * 0.65f), ImVec2(x - r * 0.15f, y + r * 0.65f), col, 1.1f);
            break;
        }
    }
}

// Компактная кнопка тулбара с векторной иконкой и (опционально) подписью.
inline bool toolbarButton(const char* id, IconKind icon, const char* label,
                          bool active, int themeId, const char* tooltip = nullptr) {
    const ThemePalette& p = themePalette(themeId);
    const float h = 22.0f;
    const float iconPad = 18.0f;
    float textW = (label && label[0]) ? ImGui::CalcTextSize(label).x + 8.0f : 0.0f;
    const float w = iconPad + textW + 4.0f;

    ImGui::PushID(id);
    const ImVec2 pos = ImGui::GetCursorScreenPos();
    const bool clicked = ImGui::InvisibleButton("##tb", ImVec2(w, h));
    const bool hovered = ImGui::IsItemHovered();
    const bool held    = ImGui::IsItemActive();

    ImDrawList* dl = ImGui::GetWindowDrawList();
    ImVec4 bg = active ? ImVec4(p.accent.x, p.accent.y, p.accent.z, p.isLight ? 0.20f : 0.34f)
                       : (held ? p.bgHeaderActive : (hovered ? p.bgHeaderHover : ImVec4(0, 0, 0, 0)));
    if (bg.w > 0.01f) {
        dl->AddRectFilled(pos, ImVec2(pos.x + w, pos.y + h), toU32(bg), 2.0f);
    }
    if (active || hovered) {
        dl->AddRect(pos, ImVec2(pos.x + w, pos.y + h),
                    toU32(active ? p.accent : p.borderStrong), 2.0f);
    }
    const ImU32 icCol = toU32(active ? p.accent : p.textPrimary);
    drawVectorIcon(dl, icon, ImVec2(pos.x + 11.0f, pos.y + h * 0.5f), 6.2f, icCol, true);
    if (label && label[0]) {
        const float ty = pos.y + (h - ImGui::GetTextLineHeight()) * 0.5f;
        dl->AddText(ImVec2(pos.x + 21.0f, ty), toU32(p.textPrimary), label);
    }
    if (hovered && tooltip && tooltip[0]) ImGui::SetTooltip("%s", tooltip);
    ImGui::PopID();
    return clicked;
}

// Строка Pipeline Browser (как в ParaView): отступ дерева, переключатель-глаз,
// иконка типа узла, название и цветовой индикатор статуса (опционально).
inline bool pipelineRow(const char* id, int depth, IconKind icon, const char* name,
                        bool selected, bool hasEye, bool* eyeValue,
                        int themeId, int statusBadge = 0 /*0=none,1=ok,2=run,3=err*/,
                        const char* badgeText = nullptr) {
    const ThemePalette& p = themePalette(themeId);
    const float rowH = std::max(21.0f, ImGui::GetTextLineHeight() + 5.0f);
    const float availW = std::max(60.0f, ImGui::GetContentRegionAvail().x);

    ImGui::PushID(id);
    const ImVec2 pos = ImGui::GetCursorScreenPos();
    ImDrawList* dl = ImGui::GetWindowDrawList();

    // Сначала обрабатываем клик по глазку (если он есть), чтобы строка и глазок не конфликтовали.
    bool eyeClicked = false;
    const float eyeX = pos.x + 3.0f;
    const float eyeW = 20.0f;
    if (hasEye && eyeValue) {
        ImGui::SetCursorScreenPos(ImVec2(eyeX, pos.y));
        if (ImGui::InvisibleButton("##eye", ImVec2(eyeW, rowH))) {
            *eyeValue = !(*eyeValue);
            eyeClicked = true;
        }
    }

    const float bodyX = pos.x + 24.0f + (float)depth * 13.0f;
    const float bodyW = std::max(24.0f, pos.x + availW - bodyX);
    ImGui::SetCursorScreenPos(ImVec2(bodyX, pos.y));
    const bool rowClicked = ImGui::InvisibleButton("##node", ImVec2(bodyW, rowH));
    const bool rowHovered = ImGui::IsItemHovered();

    // Фон выделения/наведения на всю ширину строки
    if (selected || rowHovered) {
        const ImVec4 bg = selected
            ? ImVec4(p.accent.x, p.accent.y, p.accent.z, p.isLight ? 0.22f : 0.34f)
            : ImVec4(p.bgHeaderHover.x, p.bgHeaderHover.y, p.bgHeaderHover.z, 0.55f);
        dl->AddRectFilled(pos, ImVec2(pos.x + availW, pos.y + rowH), toU32(bg), 2.0f);
        if (selected) {
            dl->AddRectFilled(pos, ImVec2(pos.x + 2.5f, pos.y + rowH), toU32(p.accent));
        }
    }

    // Вертикальные линии дерева ParaView
    if (depth > 0) {
        const ImU32 lc = toU32(p.border);
        const float lx = pos.x + 24.0f + (float)(depth - 1) * 13.0f + 5.0f;
        dl->AddLine(ImVec2(lx, pos.y), ImVec2(lx, pos.y + rowH * 0.55f), lc, 1.0f);
        dl->AddLine(ImVec2(lx, pos.y + rowH * 0.55f), ImVec2(lx + 7.0f, pos.y + rowH * 0.55f), lc, 1.0f);
    }

    // Иконка «глаз»
    if (hasEye && eyeValue) {
        const ImU32 ec = toU32(*eyeValue ? p.eyeOn : p.eyeOff);
        drawVectorIcon(dl, IconKind::Eye, ImVec2(eyeX + eyeW * 0.5f, pos.y + rowH * 0.5f),
                       5.8f, ec, *eyeValue);
    }

    // Иконка типа узла
    const ImU32 nc = toU32(selected ? p.accent : p.textMuted);
    drawVectorIcon(dl, icon, ImVec2(bodyX + 8.0f, pos.y + rowH * 0.5f), 5.5f, nc, true);

    // Подпись узла (с защитным отступом от правого бейджа)
    const float ty = pos.y + (rowH - ImGui::GetTextLineHeight()) * 0.5f;
    float rightEdge = pos.x + availW - 4.0f;
    if (badgeText && badgeText[0]) {
        const float bw = ImGui::CalcTextSize(badgeText).x + 8.0f;
        rightEdge -= bw + 4.0f;
        ImVec4 bc = p.textMuted;
        if (statusBadge == 1) bc = p.okCol;
        else if (statusBadge == 2) bc = p.accent;
        else if (statusBadge == 3) bc = p.errCol;
        dl->AddText(ImVec2(rightEdge + 6.0f, ty), toU32(bc), badgeText);
    } else if (statusBadge != 0) {
        const ImVec4 dotCol = (statusBadge == 1) ? p.okCol : (statusBadge == 2 ? p.accent : p.errCol);
        dl->AddCircleFilled(ImVec2(rightEdge - 5.0f, pos.y + rowH * 0.5f), 3.5f, toU32(dotCol));
        rightEdge -= 12.0f;
    }

    dl->PushClipRect(ImVec2(bodyX + 17.0f, pos.y), ImVec2(rightEdge, pos.y + rowH), true);
    dl->AddText(ImVec2(bodyX + 18.0f, ty), toU32(p.textPrimary), name);
    dl->PopClipRect();

    ImGui::SetCursorScreenPos(ImVec2(pos.x, pos.y + rowH + 1.0f));
    ImGui::Dummy(ImVec2(0.0f, 0.0f));
    ImGui::PopID();
    (void)eyeClicked;
    return rowClicked;
}

// Заголовок секции Properties в стиле ParaView (с чёткой полосой).
inline bool sectionHeader(const char* label, int themeId, bool defaultOpen = true) {
    const ThemePalette& p = themePalette(themeId);
    ImGui::PushStyleColor(ImGuiCol_Header, p.bgHeader);
    ImGui::PushStyleColor(ImGuiCol_HeaderHovered, p.bgHeaderHover);
    ImGui::PushStyleColor(ImGuiCol_HeaderActive, p.bgHeaderActive);
    const ImGuiTreeNodeFlags fl = defaultOpen ? ImGuiTreeNodeFlags_DefaultOpen : ImGuiTreeNodeFlags_None;
    const bool open = ImGui::CollapsingHeader(label, fl);
    ImGui::PopStyleColor(3);
    return open;
}

// Векторный инженерный график (для сходимости и телеметрии в Split View и нижнем доке).
inline void drawEngineeringPlot(const char* title, const float* values, int count,
                                ImU32 lineCol, float height, int themeId,
                                const char* unit = nullptr) {
    const ThemePalette& p = themePalette(themeId);
    const float w = std::max(80.0f, ImGui::GetContentRegionAvail().x);
    const float h = std::max(44.0f, height);

    float lo = 1e30f, hi = -1e30f, lastVal = 0.0f;
    int valid = 0;
    for (int i = 0; i < count; ++i) {
        const float v = values[i];
        if (!std::isfinite(v)) continue;
        if (v < lo) lo = v;
        if (v > hi) hi = v;
        lastVal = v;
        ++valid;
    }
    if (valid == 0) { lo = 0.0f; hi = 1.0f; }
    else if (hi - lo < 1e-12f) { lo -= 0.5f; hi += 0.5f; }

    char hdr[160];
    if (valid > 0)
        std::snprintf(hdr, sizeof(hdr), "%s: %.4g%s%s  [%.3g .. %.3g]",
                      title, lastVal, unit ? " " : "", unit ? unit : "", lo, hi);
    else
        std::snprintf(hdr, sizeof(hdr), "%s: --", title);
    ImGui::TextColored(p.textPrimary, "%s", hdr);

    const ImVec2 pos = ImGui::GetCursorScreenPos();
    ImGui::InvisibleButton(title, ImVec2(w, h));
    const bool hovered = ImGui::IsItemHovered();

    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->AddRectFilled(pos, ImVec2(pos.x + w, pos.y + h), toU32(p.plotBg), 2.0f);
    dl->AddRect(pos, ImVec2(pos.x + w, pos.y + h), toU32(p.border), 2.0f);

    // Сетка 4x2
    const ImU32 gc = toU32(p.plotGrid);
    for (int gy = 1; gy <= 3; ++gy) {
        const float yy = pos.y + (h * gy) / 4.0f;
        dl->AddLine(ImVec2(pos.x + 1.0f, yy), ImVec2(pos.x + w - 1.0f, yy), gc, 1.0f);
    }
    for (int gx = 1; gx <= 4; ++gx) {
        const float xx = pos.x + (w * gx) / 5.0f;
        dl->AddLine(ImVec2(xx, pos.y + 1.0f), ImVec2(xx, pos.y + h - 1.0f), gc, 1.0f);
    }

    if (count >= 2 && valid >= 2) {
        const float pad = 4.0f;
        const float plotH = std::max(4.0f, h - pad * 2.0f);
        const float invRange = 1.0f / (hi - lo);
        ImVec2 prev(0, 0);
        bool hasPrev = false;
        for (int i = 0; i < count; ++i) {
            const float v = values[i];
            if (!std::isfinite(v)) { hasPrev = false; continue; }
            const float fx = (float)i / (float)(count - 1);
            const float fy = (v - lo) * invRange;
            const ImVec2 pt(pos.x + 2.0f + fx * (w - 4.0f),
                            pos.y + h - pad - fy * plotH);
            if (hasPrev) dl->AddLine(prev, pt, lineCol, 1.6f);
            prev = pt;
            hasPrev = true;
        }
        if (hovered) {
            const float mx = ImGui::GetIO().MousePos.x;
            float t = (mx - (pos.x + 2.0f)) / std::max(1.0f, w - 4.0f);
            t = std::max(0.0f, std::min(1.0f, t));
            const int idx = std::max(0, std::min(count - 1, (int)std::lround(t * (count - 1))));
            const float v = values[idx];
            if (std::isfinite(v)) {
                const float cx = pos.x + 2.0f + ((float)idx / (float)(count - 1)) * (w - 4.0f);
                const float cy = pos.y + h - pad - ((v - lo) * invRange) * plotH;
                dl->AddLine(ImVec2(cx, pos.y + 1.0f), ImVec2(cx, pos.y + h - 1.0f), toU32(p.textMuted), 1.0f);
                dl->AddCircleFilled(ImVec2(cx, cy), 3.2f, lineCol);
                ImGui::SetTooltip("#%d: %.5g%s%s", idx, v, unit ? " " : "", unit ? unit : "");
            }
        }
    }
}

// 3D-ориентатор осей XYZ в углу 3D-вида (как Orientation Axes в ParaView).
inline void drawOrientationGizmo(ImDrawList* dl, const ImVec2& origin, float radius,
                                 float yawDeg, float pitchDeg, int themeId) {
    if (!dl || radius < 12.0f) return;
    const ThemePalette& p = themePalette(themeId);
    const float yr = glm::radians(yawDeg);
    const float pr = glm::radians(pitchDeg);

    // Базис камеры: forward -> right, up
    const glm::vec3 fwd(std::cos(yr) * std::cos(pr), std::sin(pr), std::sin(yr) * std::cos(pr));
    const glm::vec3 right = glm::normalize(glm::cross(fwd, glm::vec3(0.0f, 1.0f, 0.0f)));
    const glm::vec3 up    = glm::normalize(glm::cross(right, fwd));

    dl->AddCircleFilled(origin, radius + 10.0f, toU32(p.overlayBg), 24);
    dl->AddCircle(origin, radius + 10.0f, toU32(p.overlayBorder), 24, 1.0f);

    struct AxisVis { const char* name; glm::vec3 dir; ImU32 col; float depth; ImVec2 end; };
    AxisVis axes[3] = {
        { "X", glm::vec3(1, 0, 0), IM_COL32(235, 80, 75, 255),  0.0f, ImVec2(0, 0) },
        { "Y", glm::vec3(0, 1, 0), IM_COL32(85, 205, 105, 255), 0.0f, ImVec2(0, 0) },
        { "Z", glm::vec3(0, 0, 1), IM_COL32(85, 155, 245, 255), 0.0f, ImVec2(0, 0) }
    };
    for (int i = 0; i < 3; ++i) {
        const float px = glm::dot(axes[i].dir, right);
        const float py = glm::dot(axes[i].dir, up);
        axes[i].depth = glm::dot(axes[i].dir, fwd);
        axes[i].end = ImVec2(origin.x + px * radius, origin.y - py * radius);
    }
    // Сортируем от дальних к ближним
    std::sort(axes, axes + 3, [](const AxisVis& a, const AxisVis& b) { return a.depth > b.depth; });
    for (int i = 0; i < 3; ++i) {
        dl->AddLine(origin, axes[i].end, axes[i].col, 2.0f);
        dl->AddCircleFilled(axes[i].end, 3.0f, axes[i].col);
        dl->AddText(ImVec2(axes[i].end.x + 4.0f, axes[i].end.y - 6.0f), axes[i].col, axes[i].name);
    }
    dl->AddCircleFilled(origin, 2.5f, toU32(p.textPrimary));
}

} // namespace aeroui

#endif // AEROS_UI_WIDGETS_H
