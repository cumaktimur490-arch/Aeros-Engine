#pragma once
// ============================================================================
// AerosUI — standalone C++17 immediate-mode CAD/CAE UI engine
// Zero Dear ImGui dependency. Uses libs/stb/{stb_rectpack,stb_truetype}.h
// and ../ui_png_icons.h for 19 Carbon Design System 32x32 RGBA masks.
// ============================================================================

#include <cstdint>
#include <cstddef>
#include <string>
#include <vector>
#include <unordered_map>

namespace aerosui {

struct Vec2 {
    float x = 0.0f;
    float y = 0.0f;
    Vec2() = default;
    Vec2(float x_, float y_) : x(x_), y(y_) {}
    Vec2 operator+(const Vec2& o) const { return {x + o.x, y + o.y}; }
    Vec2 operator-(const Vec2& o) const { return {x - o.x, y - o.y}; }
    Vec2 operator*(float s) const { return {x * s, y * s}; }
};

struct Vec4 {
    float x = 0.0f, y = 0.0f, z = 0.0f, w = 0.0f;
    Vec4() = default;
    Vec4(float x_, float y_, float z_, float w_) : x(x_), y(y_), z(z_), w(w_) {}
};

struct Rect {
    float x = 0.0f, y = 0.0f, w = 0.0f, h = 0.0f;
    Rect() = default;
    Rect(float x_, float y_, float w_, float h_) : x(x_), y(y_), w(w_), h(h_) {}
    float right() const { return x + w; }
    float bottom() const { return y + h; }
    bool contains(Vec2 p) const {
        return p.x >= x && p.x < x + w && p.y >= y && p.y < y + h;
    }
};

using Color32 = uint32_t; // 0xAABBGGRR (little-endian RGBA8)

inline constexpr Color32 rgba(uint8_t r, uint8_t g, uint8_t b, uint8_t a = 255) {
    return (uint32_t(a) << 24) | (uint32_t(b) << 16) | (uint32_t(g) << 8) | uint32_t(r);
}

inline Color32 rgbaF(float r, float g, float b, float a = 1.0f) {
    auto cl = [](float v) -> uint8_t {
        if (v <= 0.0f) return 0;
        if (v >= 1.0f) return 255;
        return static_cast<uint8_t>(v * 255.0f + 0.5f);
    };
    return rgba(cl(r), cl(g), cl(b), cl(a));
}

inline uint32_t fnv1aHash(const char* str, uint32_t seed = 2166136261u) {
    uint32_t h = seed;
    if (!str) return h;
    for (const unsigned char* p = reinterpret_cast<const unsigned char*>(str); *p; ++p) {
        h ^= *p;
        h *= 16777619u;
    }
    return h ? h : 1u;
}

inline uint32_t fnv1aHashBytes(const void* data, size_t len, uint32_t seed = 2166136261u) {
    uint32_t h = seed;
    const auto* p = static_cast<const unsigned char*>(data);
    for (size_t i = 0; i < len; ++i) {
        h ^= p[i];
        h *= 16777619u;
    }
    return h ? h : 1u;
}

// ---------- UTF-8 helpers ----------
uint32_t decodeUtf8(const char*& p, const char* end);
size_t encodeUtf8(uint32_t cp, char out[4]);

// ---------- 2D DrawList ----------
struct DrawVert {
    float x, y;
    float u, v;
    Color32 col;
};

struct DrawCmd {
    Rect clipRect;
    uint64_t textureId = 0; // 0 = default atlas texture
    uint32_t idxOffset = 0;
    uint32_t elemCount = 0;
};

struct FontAtlas;

class DrawList {
public:
    std::vector<DrawVert> vtx;
    std::vector<uint32_t> idx;
    std::vector<DrawCmd> cmds;
    std::vector<Rect> clipStack;
    const FontAtlas* font = nullptr;
    Vec2 whiteUv{0.0f, 0.0f};

    void clear();
    void pushClipRect(const Rect& r, bool intersectWithCurrent = true);
    void popClipRect();
    Rect currentClipRect() const;

    void addRectFilled(Vec2 pMin, Vec2 pMax, Color32 col, float rounding = 0.0f);
    void addRectFilledMultiColor(Vec2 pMin, Vec2 pMax,
                                 Color32 colTL, Color32 colTR,
                                 Color32 colBR, Color32 colBL);
    void addRect(Vec2 pMin, Vec2 pMax, Color32 col, float rounding = 0.0f, float thickness = 1.0f);
    void addLine(Vec2 a, Vec2 b, Color32 col, float thickness = 1.0f);
    void addPolyline(const Vec2* pts, int count, Color32 col, bool closed = false, float thickness = 1.0f);
    void addTriangleFilled(Vec2 a, Vec2 b, Vec2 c, Color32 col);
    void addCircleFilled(Vec2 center, float radius, Color32 col, int segments = 20);
    void addCircle(Vec2 center, float radius, Color32 col, int segments = 20, float thickness = 1.0f);
    void addImage(uint64_t texId, Vec2 pMin, Vec2 pMax, Vec2 uv0, Vec2 uv1, Color32 tint = 0xFFFFFFFFu);
    void addText(Vec2 pos, Color32 col, const char* text, const char* textEnd = nullptr, float fontScale = 1.0f);
    void addTextWrapped(Vec2 pos, float wrapWidth, Color32 col, const char* text, float fontScale = 1.0f);

private:
    void ensureCmd(uint64_t texId);
    void pushQuadUV(Vec2 pMin, Vec2 pMax, Vec2 uv0, Vec2 uv1, Color32 col);
};

// ---------- Glyph & Icon Atlas ----------
struct GlyphMetric {
    float x0 = 0, y0 = 0, x1 = 0, y1 = 0;
    float u0 = 0, v0 = 0, u1 = 0, v1 = 0;
    float advanceX = 8.0f;
};

struct IconRect {
    Vec2 uv0{0.0f, 0.0f};
    Vec2 uv1{0.0f, 0.0f};
    int w = 32;
    int h = 32;
    bool valid = false;
};

struct FontAtlas {
    int width = 0;
    int height = 0;
    std::vector<uint8_t> rgbaPixels; // width * height * 4
    Vec2 whiteUv{0.0f, 0.0f};
    float fontSize = 15.0f;
    float ascent = 12.0f;
    float descent = -3.0f;
    float lineHeight = 18.0f;
    std::unordered_map<uint32_t, GlyphMetric> glyphs;
    IconRect icons[19];
    uint64_t gpuTexId = 0;
    bool dirty = true;

    // Build atlas: optional TTF path/memory; always packs white pixel + 19 PNG icons
    // and falls back to crisp built-in 5x7 ASCII+Latin bitmap glyphs if no TTF is provided.
    bool build(const char* ttfPath = nullptr, float pixelHeight = 15.0f);
    bool buildFromMemory(const uint8_t* ttfBytes, size_t ttfSize, float pixelHeight = 15.0f);

    const GlyphMetric* findGlyph(uint32_t codepoint) const;
    Vec2 calcTextSize(const char* text, const char* textEnd = nullptr,
                      float wrapWidth = 0.0f, float fontScale = 1.0f) const;
    const IconRect& icon(int slot) const;
};

// ---------- Input & Keycodes ----------
enum class Key : int {
    None = 0,
    Tab, Left, Right, Up, Down, Home, End, PageUp, PageDown,
    Backspace, Delete, Enter, Escape, Space,
    A, C, V, X, Y, Z,
    Count
};

struct InputState {
    Vec2 displaySize{1280.0f, 720.0f};
    float deltaTime = 1.0f / 60.0f;
    Vec2 mousePos{-1.0f, -1.0f};
    Vec2 mousePrevPos{-1.0f, -1.0f};
    Vec2 mouseDelta{0.0f, 0.0f};
    bool mouseDown[3] = {false, false, false};
    bool mouseClicked[3] = {false, false, false};
    bool mouseReleased[3] = {false, false, false};
    bool mouseDoubleClicked[3] = {false, false, false};
    double lastClickTime[3] = {-10.0, -10.0, -10.0};
    Vec2 lastClickPos[3] = {{0,0}, {0,0}, {0,0}};
    float mouseWheel = 0.0f;

    bool ctrl = false;
    bool shift = false;
    bool alt = false;
    bool keysDown[static_cast<int>(Key::Count)] = {};
    bool keysPressed[static_cast<int>(Key::Count)] = {};
    std::string inputChars; // UTF-8 chars typed this frame

    std::string (*getClipboard)(void* user) = nullptr;
    void (*setClipboard)(void* user, const char* text) = nullptr;
    void* clipboardUser = nullptr;

    void newFrame(float dt, Vec2 dispSize, double nowSec);
    void endFrame();
    void feedMousePos(float x, float y);
    void feedMouseButton(int btn, bool down, double nowSec);
    void feedMouseWheel(float dy);
    void feedKey(Key k, bool down);
    void feedChar(uint32_t codepoint);
};

// ---------- Theme ----------
struct ThemePalette {
    Color32 bgWindow = rgba(32, 34, 39, 255);
    Color32 bgPanel = rgba(38, 41, 47, 255);
    Color32 bgHeader = rgba(48, 52, 60, 255);
    Color32 bgHeaderHover = rgba(60, 66, 77, 255);
    Color32 bgFrame = rgba(26, 28, 33, 255);
    Color32 bgFrameHover = rgba(34, 38, 45, 255);
    Color32 bgButton = rgba(52, 57, 67, 255);
    Color32 bgButtonHover = rgba(68, 76, 90, 255);
    Color32 bgButtonActive = rgba(53, 121, 214, 255);
    Color32 accent = rgba(66, 150, 250, 255);
    Color32 border = rgba(62, 67, 78, 255);
    Color32 separator = rgba(58, 62, 72, 255);
    Color32 text = rgba(232, 236, 242, 255);
    Color32 textMuted = rgba(154, 162, 176, 255);
    Color32 popupBg = rgba(30, 32, 38, 248);
    Color32 scrollbarBg = rgba(24, 26, 30, 180);
    Color32 scrollbarGrab = rgba(84, 91, 105, 220);
    float rounding = 4.0f;
    float itemSpacingX = 6.0f;
    float itemSpacingY = 5.0f;
    float paddingX = 8.0f;
    float paddingY = 6.0f;
};

ThemePalette makeDarkPalette();
ThemePalette makeLightPalette();

// ---------- Widget / Layout State ----------
struct PanelState {
    uint32_t id = 0;
    Rect bounds;
    Rect innerRect;
    Vec2 cursor{0, 0};
    Vec2 prevItemMin{0, 0};
    Vec2 prevItemMax{0, 0};
    Vec2 contentMax{0, 0};
    float scrollY = 0.0f;
    float contentHeight = 0.0f;
    bool sameLinePending = false;
    float sameLineSpacing = 0.0f;
    float nextItemWidth = 0.0f;
    bool isChild = false;
    bool isPopup = false;
};

struct TableColumn {
    std::string name;
    float width = 0.0f; // 0 = auto equal share
    float computedWidth = 80.0f;
};

struct TableState {
    bool active = false;
    Rect bounds;
    std::vector<TableColumn> cols;
    int colIdx = -1;
    int rowIdx = -1;
    float rowStartY = 0.0f;
    float rowMaxY = 0.0f;
    bool border = true;
};

// ---------- Main UI Context ----------
class Context {
public:
    InputState input;
    ThemePalette theme = makeDarkPalette();
    FontAtlas atlas;
    DrawList bgDraw;   // panels, widgets
    DrawList fgDraw;   // popups, menus, tooltips

    bool wantCaptureMouse = false;
    bool wantCaptureKeyboard = false;

    Context() { theme = makeDarkPalette(); }

    bool init(const char* ttfPath = nullptr, float fontSize = 15.0f);
    void setTheme(int themeId); // 0 = Graphite Dark, 1 = ParaView Light

    void beginFrame(float dt, Vec2 displaySize, double nowSec);
    void endFrame();

    // ID stack
    void pushId(const char* str);
    void pushId(int v);
    void popId();
    uint32_t makeId(const char* label) const;

    // Panels & containers
    bool beginPanel(const char* name, const Rect& bounds, bool drawBg = true, bool drawBorder = true);
    void endPanel();
    bool beginChild(const char* id, Vec2 size = {0, 0}, bool border = true);
    void endChild();

    // Layout helpers
    void sameLine(float offsetX = 0.0f, float spacing = -1.0f);
    void separator();
    void spacing(float px = 4.0f);
    void dummy(Vec2 size);
    void setNextItemWidth(float w);
    Vec2 getContentRegionAvail() const;
    Vec2 getCursorScreenPos() const;
    void setCursorScreenPos(Vec2 p);
    DrawList* getDrawList();

    // Text
    void textUnformatted(const char* text, const char* textEnd = nullptr);
    void text(const char* fmt, ...);
    void textDisabled(const char* fmt, ...);
    void textColored(Color32 col, const char* fmt, ...);
    void textWrapped(const char* fmt, ...);
    void bulletText(const char* fmt, ...);

    // Core widgets
    bool button(const char* label, Vec2 size = {0, 0});
    bool smallButton(const char* label);
    bool iconButton(const char* id, int iconSlot, const char* label = nullptr,
                    bool active = false, float iconSize = 16.0f);
    bool checkbox(const char* label, bool* v);
    bool selectable(const char* label, bool selected = false, Vec2 size = {0, 0});
    bool collapsingHeader(const char* label, bool defaultOpen = false);
    bool treeNode(const char* label, bool defaultOpen = false);
    void treePop();

    bool sliderFloat(const char* label, float* v, float vMin, float vMax, const char* fmt = "%.3f");
    bool sliderInt(const char* label, int* v, int vMin, int vMax);
    bool inputFloat(const char* label, float* v, float step = 0.0f, const char* fmt = "%.3f");
    bool inputDouble(const char* label, double* v, double step = 0.0, const char* fmt = "%.4g");
    bool inputText(const char* label, char* buf, size_t bufSize);
    bool combo(const char* label, int* currentItem, const char* const items[], int itemsCount);
    bool colorEdit3(const char* label, float colRGB[3]);
    void plotLines(const char* label, const float* values, int count,
                   float scaleMin = 0.0f, float scaleMax = 0.0f, float height = 60.0f);

    // Menus, popups, tooltips
    bool beginMenuBar(const Rect& barRect);
    void endMenuBar();
    bool beginMenu(const char* label);
    void endMenu();
    bool menuItem(const char* label, const char* shortcut = nullptr, bool selected = false, bool enabled = true);
    void openPopup(const char* id);
    bool beginPopup(const char* id, Vec2 size = {220.0f, 0.0f});
    void endPopup();
    void closeCurrentPopup();
    void setTooltip(const char* fmt, ...);

    // Tables
    bool beginTable(const char* id, int columns, bool border = true);
    void tableSetupColumn(const char* label, float initWidth = 0.0f);
    void tableHeadersRow();
    void tableNextRow();
    bool tableNextColumn();
    void endTable();

    // Queries & automation
    bool isItemHovered() const { return lastItemHovered_; }
    bool isItemClicked(int btn = 0) const { return lastItemClicked_[btn]; }
    uint32_t lastItemId() const { return lastItemId_; }
    void queueActivateItem(uint32_t id);

private:
    std::vector<uint32_t> idStack_;
    std::vector<PanelState> panelStack_;
    std::unordered_map<uint32_t, float> scrollMap_;
    std::unordered_map<uint32_t, bool> openMap_;

    uint32_t hotId_ = 0;
    uint32_t activeId_ = 0;
    uint32_t focusedId_ = 0;
    uint32_t queuedActivateId_ = 0;

    uint32_t lastItemId_ = 0;
    bool lastItemHovered_ = false;
    bool lastItemClicked_[3] = {false, false, false};

    // Text editing state for active inputText / numeric edit
    uint32_t editId_ = 0;
    std::string editBuf_;
    size_t editCursor_ = 0;
    bool editFromNumeric_ = false;

    // Active combo / popup / menu state
    uint32_t openComboId_ = 0;
    Rect openComboRect_{};
    uint32_t openPopupId_ = 0;
    Vec2 openPopupPos_{0, 0};
    uint32_t openMenuId_ = 0;
    Rect openMenuRect_{};
    bool menuBarActive_ = false;
    bool inMenuPopup_ = false;

    std::string pendingTooltip_;
    TableState table_;
    std::vector<Vec2> tableDeferredStack_; // unused placeholder

    PanelState* curPanel();
    const PanelState* curPanel() const;
    Vec2 allocItem(Vec2 size, float* outLabelX = nullptr);
    void finishItem(uint32_t id, const Rect& r, bool* outHovered, bool* outClicked);
    float defaultItemWidth() const;
    float lineFrameHeight() const;
    std::string formatLabel(const char* label) const;
    void drawInputTextBox(uint32_t id, const Rect& box, std::string& str, bool* committed);
};

} // namespace aerosui
