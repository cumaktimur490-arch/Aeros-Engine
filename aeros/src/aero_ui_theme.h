#ifndef AEROS_UI_THEME_H
#define AEROS_UI_THEME_H
// =====================================================
// AeroUI — палитры и стиль в духе SolidWorks (Light) и Graphite (Dark).
// Построено на одной нейтральной рампе с шагом 4px и одним техническим акцентом,
// без декоративных свечений, цветных теней и лишних скруглений.
//   1 = SolidWorks Light (по умолчанию)
//   0 = Graphite Dark
// =====================================================

#include <imgui.h>
#include <glm/glm.hpp>
#include "lang.h"

namespace aeroui {

enum ThemeId {
    ThemeGraphiteDark = 0,
    ThemeParaViewLight = 1,
    ThemeSolidWorksLight = 1,
    ThemeCount = 2
};

struct ThemePalette {
    int id;
    bool isLight;

    ImVec4 bgCanvas;        // фон под окнами / меню / лентой
    ImVec4 bgPanel;         // фон пристыкованных панелей
    ImVec4 bgInput;         // поля ввода, таблицы, списки
    ImVec4 bgHeader;        // заголовки секций PropertyManager и колонок
    ImVec4 bgHeaderHover;
    ImVec4 bgHeaderActive;
    ImVec4 bgRowAlt;        // чётные/нечётные строки таблиц
    ImVec4 bgToolbar;       // панель CommandManager
    ImVec4 bgStatus;        // строка состояния

    ImVec4 border;          // чёткая граница 1px hairline
    ImVec4 borderStrong;    // разделитель секций / сплиттер

    ImVec4 textPrimary;
    ImVec4 textMuted;
    ImVec4 textOnAccent;

    ImVec4 accent;          // активный выбор, вкладка, фокус
    ImVec4 accentHover;
    ImVec4 accentActive;

    ImVec4 applyReady;      // кнопка Применить / OK
    ImVec4 applyHover;
    ImVec4 okCol;
    ImVec4 warnCol;
    ImVec4 errCol;

    ImVec4 eyeOn;
    ImVec4 eyeOff;
    ImVec4 splitterGlow;    // акцент сплиттера при наведении (спокойный тон без свечения)

    ImVec4 overlayBg;       // полупрозрачная подложка триады / шкалы / Heads-up toolbar
    ImVec4 overlayBorder;
    ImVec4 plotGrid;
    ImVec4 plotBg;

    glm::vec3 suggestedViewportBg;
};

inline const ThemePalette& themePalette(int id) {
    // 0: Graphite Dark (строгая нейтральная рампа)
    static const ThemePalette dark = {
        ThemeGraphiteDark, false,
        ImVec4(0.078f, 0.078f, 0.082f, 1.00f), // bgCanvas      #141415
        ImVec4(0.098f, 0.098f, 0.106f, 1.00f), // bgPanel       #19191B
        ImVec4(0.067f, 0.071f, 0.078f, 1.00f), // bgInput       #111214
        ImVec4(0.137f, 0.137f, 0.145f, 1.00f), // bgHeader      #232325
        ImVec4(0.173f, 0.176f, 0.188f, 1.00f), // bgHeaderHover #2C2D30
        ImVec4(0.204f, 0.212f, 0.227f, 1.00f), // bgHeaderActive #34363A
        ImVec4(0.114f, 0.114f, 0.122f, 1.00f), // bgRowAlt      #1D1D1F
        ImVec4(0.110f, 0.110f, 0.118f, 1.00f), // bgToolbar     #1C1C1E
        ImVec4(0.078f, 0.078f, 0.082f, 1.00f), // bgStatus      #141415

        ImVec4(0.184f, 0.192f, 0.212f, 1.00f), // border        #2F3136
        ImVec4(0.267f, 0.278f, 0.306f, 1.00f), // borderStrong  #44474E

        ImVec4(0.929f, 0.929f, 0.929f, 1.00f), // textPrimary   #EDEDED
        ImVec4(0.541f, 0.557f, 0.588f, 1.00f), // textMuted     #8A8E96
        ImVec4(1.000f, 1.000f, 1.000f, 1.00f), // textOnAccent

        ImVec4(0.184f, 0.478f, 0.898f, 1.00f), // accent        #2F7AE5
        ImVec4(0.247f, 0.533f, 0.933f, 1.00f), // accentHover
        ImVec4(0.145f, 0.396f, 0.765f, 1.00f), // accentActive

        ImVec4(0.180f, 0.560f, 0.340f, 1.00f), // applyReady
        ImVec4(0.220f, 0.640f, 0.400f, 1.00f), // applyHover
        ImVec4(0.298f, 0.765f, 0.541f, 1.00f), // okCol         #4CC38A
        ImVec4(0.851f, 0.608f, 0.149f, 1.00f), // warnCol       #D99B26
        ImVec4(0.898f, 0.282f, 0.302f, 1.00f), // errCol        #E5484D

        ImVec4(0.340f, 0.610f, 0.940f, 1.00f), // eyeOn
        ImVec4(0.420f, 0.435f, 0.465f, 0.80f), // eyeOff
        ImVec4(0.184f, 0.478f, 0.898f, 0.80f), // splitterGlow

        ImVec4(0.098f, 0.098f, 0.106f, 0.90f), // overlayBg
        ImVec4(0.240f, 0.250f, 0.275f, 1.00f), // overlayBorder
        ImVec4(0.210f, 0.220f, 0.240f, 0.75f), // plotGrid
        ImVec4(0.067f, 0.071f, 0.078f, 1.00f), // plotBg
        glm::vec3(0.13f, 0.15f, 0.19f)         // suggestedViewportBg
    };

    // 1: SolidWorks Light (светлый машиностроительный CAD)
    static const ThemePalette light = {
        ThemeSolidWorksLight, true,
        ImVec4(0.918f, 0.925f, 0.937f, 1.00f), // bgCanvas      #EAECEF
        ImVec4(0.957f, 0.961f, 0.969f, 1.00f), // bgPanel       #F4F5F7
        ImVec4(1.000f, 1.000f, 1.000f, 1.00f), // bgInput       #FFFFFF
        ImVec4(0.875f, 0.890f, 0.910f, 1.00f), // bgHeader      #DFE3E8
        ImVec4(0.824f, 0.847f, 0.878f, 1.00f), // bgHeaderHover #D2D8E0
        ImVec4(0.769f, 0.800f, 0.843f, 1.00f), // bgHeaderActive #C4CCD7
        ImVec4(0.933f, 0.941f, 0.953f, 1.00f), // bgRowAlt      #EEF0F3
        ImVec4(0.925f, 0.933f, 0.949f, 1.00f), // bgToolbar     #ECEEF2
        ImVec4(0.886f, 0.898f, 0.918f, 1.00f), // bgStatus      #E2E5EA

        ImVec4(0.776f, 0.800f, 0.831f, 1.00f), // border        #C6CCD4
        ImVec4(0.639f, 0.675f, 0.722f, 1.00f), // borderStrong  #A3ACB8

        ImVec4(0.106f, 0.122f, 0.141f, 1.00f), // textPrimary   #1B1F24
        ImVec4(0.349f, 0.380f, 0.431f, 1.00f), // textMuted     #59616E
        ImVec4(1.000f, 1.000f, 1.000f, 1.00f), // textOnAccent

        ImVec4(0.114f, 0.435f, 0.910f, 1.00f), // accent        #1D6FE8 (SolidWorks blue)
        ImVec4(0.102f, 0.376f, 0.800f, 1.00f), // accentHover
        ImVec4(0.082f, 0.314f, 0.678f, 1.00f), // accentActive

        ImVec4(0.137f, 0.490f, 0.263f, 1.00f), // applyReady    #237D43 (SolidWorks OK green)
        ImVec4(0.165f, 0.565f, 0.310f, 1.00f), // applyHover
        ImVec4(0.137f, 0.490f, 0.263f, 1.00f), // okCol         #237D43
        ImVec4(0.710f, 0.408f, 0.000f, 1.00f), // warnCol       #B56800
        ImVec4(0.761f, 0.208f, 0.169f, 1.00f), // errCol        #C2352B

        ImVec4(0.114f, 0.435f, 0.910f, 1.00f), // eyeOn
        ImVec4(0.560f, 0.595f, 0.645f, 0.85f), // eyeOff
        ImVec4(0.114f, 0.435f, 0.910f, 0.85f), // splitterGlow

        ImVec4(0.965f, 0.970f, 0.980f, 0.92f), // overlayBg
        ImVec4(0.720f, 0.750f, 0.790f, 1.00f), // overlayBorder
        ImVec4(0.845f, 0.865f, 0.895f, 0.90f), // plotGrid
        ImVec4(1.000f, 1.000f, 1.000f, 1.00f), // plotBg
        glm::vec3(0.85f, 0.89f, 0.94f)         // suggestedViewportBg (SolidWorks viewport light)
    };

    return (id == ThemeSolidWorksLight) ? light : dark;
}

inline const char* themeName(int id) {
    if (id == ThemeSolidWorksLight) return _TR("SolidWorks Light", "Светлая (SolidWorks)");
    return _TR("Graphite Dark", "Тёмная (Graphite)");
}

inline void applyTheme(int themeId) {
    const ThemePalette& p = themePalette(themeId);
    ImGuiStyle& s = ImGui::GetStyle();

    // 4px сетка и строгая геометрия CAD-пакета (SolidWorks): чёткие 1px линии,
    // ровные поля, отсутствие лишних теней и декоративных радиусов.
    s.WindowPadding     = ImVec2(8.0f, 8.0f);
    s.FramePadding      = ImVec2(8.0f, 4.0f);
    s.CellPadding       = ImVec2(8.0f, 4.0f);
    s.ItemSpacing       = ImVec2(8.0f, 4.0f);
    s.ItemInnerSpacing  = ImVec2(4.0f, 4.0f);
    s.IndentSpacing     = 16.0f;
    s.ScrollbarSize     = 12.0f;
    s.GrabMinSize       = 8.0f;

    s.WindowBorderSize  = 1.0f;
    s.ChildBorderSize   = 1.0f;
    s.PopupBorderSize   = 1.0f;
    s.FrameBorderSize   = 1.0f;
    s.TabBorderSize     = 0.0f;
    s.TabBarBorderSize  = 1.0f;
    s.TabBarOverlineSize= 2.0f;

    s.WindowRounding    = 0.0f;
    s.ChildRounding     = 4.0f;
    s.FrameRounding     = 4.0f;
    s.PopupRounding     = 4.0f;
    s.ScrollbarRounding = 4.0f;
    s.GrabRounding      = 2.0f;
    s.TabRounding       = 2.0f;
    s.TreeLinesFlags    = ImGuiTreeNodeFlags_DrawLinesToNodes;
    s.TreeLinesSize     = 1.0f;

    ImVec4* c = s.Colors;
    c[ImGuiCol_Text]                 = p.textPrimary;
    c[ImGuiCol_TextDisabled]         = p.textMuted;
    c[ImGuiCol_WindowBg]             = p.bgPanel;
    c[ImGuiCol_ChildBg]              = p.bgPanel;
    c[ImGuiCol_PopupBg]              = p.bgInput;
    c[ImGuiCol_Border]               = p.border;
    c[ImGuiCol_BorderShadow]         = ImVec4(0, 0, 0, 0);

    c[ImGuiCol_FrameBg]              = p.bgInput;
    c[ImGuiCol_FrameBgHovered]       = p.bgHeaderHover;
    c[ImGuiCol_FrameBgActive]        = p.bgHeaderActive;

    c[ImGuiCol_TitleBg]              = p.bgHeader;
    c[ImGuiCol_TitleBgActive]        = p.bgHeader;
    c[ImGuiCol_TitleBgCollapsed]     = p.bgCanvas;
    c[ImGuiCol_MenuBarBg]            = p.bgCanvas;

    c[ImGuiCol_ScrollbarBg]          = p.bgCanvas;
    c[ImGuiCol_ScrollbarGrab]        = p.border;
    c[ImGuiCol_ScrollbarGrabHovered] = p.borderStrong;
    c[ImGuiCol_ScrollbarGrabActive]  = p.accent;

    c[ImGuiCol_CheckMark]            = p.accent;
    c[ImGuiCol_SliderGrab]           = p.accent;
    c[ImGuiCol_SliderGrabActive]     = p.accentActive;

    c[ImGuiCol_Button]               = p.bgHeader;
    c[ImGuiCol_ButtonHovered]        = p.bgHeaderHover;
    c[ImGuiCol_ButtonActive]         = p.bgHeaderActive;

    c[ImGuiCol_Header]               = ImVec4(p.accent.x, p.accent.y, p.accent.z, p.isLight ? 0.14f : 0.24f);
    c[ImGuiCol_HeaderHovered]        = ImVec4(p.accent.x, p.accent.y, p.accent.z, p.isLight ? 0.22f : 0.34f);
    c[ImGuiCol_HeaderActive]         = ImVec4(p.accent.x, p.accent.y, p.accent.z, p.isLight ? 0.30f : 0.44f);

    c[ImGuiCol_Separator]            = p.border;
    c[ImGuiCol_SeparatorHovered]     = p.accent;
    c[ImGuiCol_SeparatorActive]      = p.accentActive;

    c[ImGuiCol_ResizeGrip]           = p.border;
    c[ImGuiCol_ResizeGripHovered]    = p.accent;
    c[ImGuiCol_ResizeGripActive]     = p.accentActive;

    c[ImGuiCol_Tab]                  = p.bgCanvas;
    c[ImGuiCol_TabHovered]           = p.bgHeaderHover;
    c[ImGuiCol_TabSelected]          = p.bgPanel;
    c[ImGuiCol_TabSelectedOverline]  = p.accent;
    c[ImGuiCol_TabDimmed]            = p.bgCanvas;
    c[ImGuiCol_TabDimmedSelected]    = p.bgPanel;

    c[ImGuiCol_TableHeaderBg]        = p.bgHeader;
    c[ImGuiCol_TableBorderStrong]    = p.borderStrong;
    c[ImGuiCol_TableBorderLight]     = p.border;
    c[ImGuiCol_TableRowBg]           = ImVec4(0, 0, 0, 0);
    c[ImGuiCol_TableRowBgAlt]        = p.bgRowAlt;

    c[ImGuiCol_TextSelectedBg]       = ImVec4(p.accent.x, p.accent.y, p.accent.z, 0.25f);
    c[ImGuiCol_NavCursor]            = p.accent;
}

} // namespace aeroui

#endif // AEROS_UI_THEME_H
