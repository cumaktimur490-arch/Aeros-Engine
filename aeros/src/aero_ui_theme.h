#ifndef AEROS_UI_THEME_H
#define AEROS_UI_THEME_H
// =====================================================
// AeroUI — инженерные темы оформления (Graphite Dark + ParaView Light).
// Две переключаемые палитры в стиле ParaView / NX / Fluent:
//   0 = Engineering Graphite (тёмная, по умолчанию)
//   1 = ParaView Classic (светлая, для дневной работы и отчётов)
// =====================================================

#include <imgui.h>
#include <glm/glm.hpp>
#include "lang.h"

namespace aeroui {

enum ThemeId {
    ThemeGraphiteDark = 0,
    ThemeParaViewLight = 1,
    ThemeCount = 2
};

struct ThemePalette {
    int id;
    bool isLight;

    ImVec4 bgCanvas;        // фон под окнами / меню
    ImVec4 bgPanel;         // фон пристыкованных панелей
    ImVec4 bgInput;         // поля ввода, таблицы, списки
    ImVec4 bgHeader;        // заголовки секций и колонок
    ImVec4 bgHeaderHover;
    ImVec4 bgHeaderActive;
    ImVec4 bgRowAlt;        // чётные/нечётные строки PropertyGrid / SpreadSheet
    ImVec4 bgToolbar;       // панель инструментов
    ImVec4 bgStatus;        // строка состояния

    ImVec4 border;          // чёткая граница 1px
    ImVec4 borderStrong;    // разделитель секций / сплиттер

    ImVec4 textPrimary;
    ImVec4 textMuted;
    ImVec4 textOnAccent;

    ImVec4 accent;          // активный выбор, вкладка, фокус
    ImVec4 accentHover;
    ImVec4 accentActive;

    ImVec4 applyReady;      // кнопка Apply (когда есть применённые изменения)
    ImVec4 applyHover;
    ImVec4 okCol;
    ImVec4 warnCol;
    ImVec4 errCol;

    ImVec4 eyeOn;
    ImVec4 eyeOff;
    ImVec4 splitterGlow;

    ImVec4 overlayBg;       // полупрозрачная подложка colorbar / gizmo в 3D-виде
    ImVec4 overlayBorder;
    ImVec4 plotGrid;
    ImVec4 plotBg;

    glm::vec3 suggestedViewportBg;
};

inline const ThemePalette& themePalette(int id) {
    static const ThemePalette dark = {
        ThemeGraphiteDark, false,
        ImVec4(0.125f, 0.133f, 0.153f, 1.00f), // bgCanvas      #202227
        ImVec4(0.165f, 0.176f, 0.200f, 1.00f), // bgPanel       #2A2D33
        ImVec4(0.106f, 0.114f, 0.133f, 1.00f), // bgInput       #1B1D22
        ImVec4(0.208f, 0.224f, 0.255f, 1.00f), // bgHeader      #353941
        ImVec4(0.255f, 0.275f, 0.314f, 1.00f), // bgHeaderHover
        ImVec4(0.290f, 0.318f, 0.365f, 1.00f), // bgHeaderActive
        ImVec4(0.145f, 0.157f, 0.180f, 1.00f), // bgRowAlt
        ImVec4(0.145f, 0.157f, 0.180f, 1.00f), // bgToolbar
        ImVec4(0.114f, 0.122f, 0.141f, 1.00f), // bgStatus

        ImVec4(0.255f, 0.278f, 0.322f, 1.00f), // border        #414752
        ImVec4(0.320f, 0.350f, 0.405f, 1.00f), // borderStrong

        ImVec4(0.910f, 0.922f, 0.941f, 1.00f), // textPrimary   #E8EBF0
        ImVec4(0.580f, 0.616f, 0.675f, 1.00f), // textMuted
        ImVec4(1.000f, 1.000f, 1.000f, 1.00f), // textOnAccent

        ImVec4(0.220f, 0.502f, 0.890f, 1.00f), // accent        #3880E3
        ImVec4(0.290f, 0.565f, 0.945f, 1.00f), // accentHover
        ImVec4(0.165f, 0.420f, 0.780f, 1.00f), // accentActive

        ImVec4(0.165f, 0.616f, 0.353f, 1.00f), // applyReady    #2A9D5A
        ImVec4(0.200f, 0.700f, 0.420f, 1.00f), // applyHover
        ImVec4(0.260f, 0.780f, 0.460f, 1.00f), // okCol
        ImVec4(0.960f, 0.710f, 0.230f, 1.00f), // warnCol
        ImVec4(0.950f, 0.330f, 0.290f, 1.00f), // errCol

        ImVec4(0.350f, 0.700f, 0.980f, 1.00f), // eyeOn
        ImVec4(0.420f, 0.450f, 0.510f, 0.70f), // eyeOff
        ImVec4(0.290f, 0.565f, 0.945f, 0.90f), // splitterGlow

        ImVec4(0.086f, 0.098f, 0.125f, 0.82f), // overlayBg
        ImVec4(0.320f, 0.360f, 0.430f, 0.90f), // overlayBorder
        ImVec4(0.240f, 0.265f, 0.310f, 0.65f), // plotGrid
        ImVec4(0.094f, 0.102f, 0.118f, 1.00f), // plotBg
        glm::vec3(0.12f, 0.14f, 0.18f)         // suggestedViewportBg
    };

    static const ThemePalette light = {
        ThemeParaViewLight, true,
        ImVec4(0.890f, 0.902f, 0.918f, 1.00f), // bgCanvas      #E3E6EA
        ImVec4(0.945f, 0.953f, 0.965f, 1.00f), // bgPanel       #F1F3F6
        ImVec4(1.000f, 1.000f, 1.000f, 1.00f), // bgInput       #FFFFFF
        ImVec4(0.865f, 0.882f, 0.906f, 1.00f), // bgHeader      #DDE1E7
        ImVec4(0.815f, 0.838f, 0.870f, 1.00f), // bgHeaderHover
        ImVec4(0.765f, 0.796f, 0.835f, 1.00f), // bgHeaderActive
        ImVec4(0.910f, 0.922f, 0.937f, 1.00f), // bgRowAlt
        ImVec4(0.918f, 0.925f, 0.937f, 1.00f), // bgToolbar
        ImVec4(0.878f, 0.890f, 0.910f, 1.00f), // bgStatus

        ImVec4(0.745f, 0.768f, 0.804f, 1.00f), // border        #BEC4CD
        ImVec4(0.610f, 0.640f, 0.690f, 1.00f), // borderStrong

        ImVec4(0.110f, 0.125f, 0.150f, 1.00f), // textPrimary   #1C2026
        ImVec4(0.410f, 0.445f, 0.500f, 1.00f), // textMuted
        ImVec4(1.000f, 1.000f, 1.000f, 1.00f), // textOnAccent

        ImVec4(0.145f, 0.388f, 0.785f, 1.00f), // accent        #2563C8
        ImVec4(0.195f, 0.450f, 0.860f, 1.00f), // accentHover
        ImVec4(0.115f, 0.325f, 0.690f, 1.00f), // accentActive

        ImVec4(0.110f, 0.530f, 0.285f, 1.00f), // applyReady    #1C8749
        ImVec4(0.140f, 0.615f, 0.340f, 1.00f), // applyHover
        ImVec4(0.090f, 0.520f, 0.260f, 1.00f), // okCol
        ImVec4(0.750f, 0.440f, 0.020f, 1.00f), // warnCol
        ImVec4(0.790f, 0.160f, 0.150f, 1.00f), // errCol

        ImVec4(0.125f, 0.380f, 0.770f, 1.00f), // eyeOn
        ImVec4(0.600f, 0.630f, 0.680f, 0.80f), // eyeOff
        ImVec4(0.145f, 0.388f, 0.785f, 0.85f), // splitterGlow

        ImVec4(0.955f, 0.962f, 0.975f, 0.88f), // overlayBg
        ImVec4(0.660f, 0.695f, 0.745f, 0.95f), // overlayBorder
        ImVec4(0.840f, 0.860f, 0.890f, 0.85f), // plotGrid
        ImVec4(0.990f, 0.992f, 0.996f, 1.00f), // plotBg
        glm::vec3(0.32f, 0.36f, 0.44f)         // suggestedViewportBg (ParaView slate blue-grey)
    };

    return (id == ThemeParaViewLight) ? light : dark;
}

inline const char* themeName(int id) {
    if (id == ThemeParaViewLight) return _TR("ParaView Light", "Светлая (ParaView)");
    return _TR("Graphite Dark", "Тёмная (Graphite)");
}

inline void applyTheme(int themeId) {
    const ThemePalette& p = themePalette(themeId);
    ImGuiStyle& s = ImGui::GetStyle();

    // Строгая геометрия инженерного CAD/CAE: чёткие 1px границы, минимальные скругления,
    // плотная информативная сетка без декоративного «воздуха».
    s.WindowPadding     = ImVec2(8.0f, 6.0f);
    s.FramePadding      = ImVec2(7.0f, 4.0f);
    s.CellPadding       = ImVec2(6.0f, 4.0f);
    s.ItemSpacing       = ImVec2(6.0f, 5.0f);
    s.ItemInnerSpacing  = ImVec2(5.0f, 4.0f);
    s.IndentSpacing     = 14.0f;
    s.ScrollbarSize     = 11.0f;
    s.GrabMinSize       = 9.0f;

    s.WindowBorderSize  = 1.0f;
    s.ChildBorderSize   = 1.0f;
    s.PopupBorderSize   = 1.0f;
    s.FrameBorderSize   = 1.0f;
    s.TabBorderSize     = 0.0f;
    s.TabBarBorderSize  = 1.0f;
    s.TabBarOverlineSize= 2.0f;

    s.WindowRounding    = 0.0f;
    s.ChildRounding     = 3.0f;
    s.FrameRounding     = 3.0f;
    s.PopupRounding     = 3.0f;
    s.ScrollbarRounding = 3.0f;
    s.GrabRounding      = 2.0f;
    s.TabRounding       = 3.0f;
    s.TreeLinesFlags    = ImGuiTreeNodeFlags_DrawLinesToNodes;
    s.TreeLinesSize     = 1.0f;

    ImVec4* c = s.Colors;
    c[ImGuiCol_Text]                 = p.textPrimary;
    c[ImGuiCol_TextDisabled]         = p.textMuted;
    c[ImGuiCol_WindowBg]             = p.bgPanel;
    c[ImGuiCol_ChildBg]              = ImVec4(p.bgPanel.x, p.bgPanel.y, p.bgPanel.z, 0.98f);
    c[ImGuiCol_PopupBg]              = p.bgPanel;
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
    c[ImGuiCol_ButtonActive]         = p.accent;

    c[ImGuiCol_Header]               = ImVec4(p.accent.x, p.accent.y, p.accent.z, p.isLight ? 0.18f : 0.28f);
    c[ImGuiCol_HeaderHovered]        = ImVec4(p.accent.x, p.accent.y, p.accent.z, p.isLight ? 0.28f : 0.40f);
    c[ImGuiCol_HeaderActive]         = ImVec4(p.accent.x, p.accent.y, p.accent.z, p.isLight ? 0.38f : 0.55f);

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
    c[ImGuiCol_TableRowBgAlt]        = ImVec4(p.bgRowAlt.x, p.bgRowAlt.y, p.bgRowAlt.z, 0.55f);

    c[ImGuiCol_TextSelectedBg]       = ImVec4(p.accent.x, p.accent.y, p.accent.z, 0.35f);
    c[ImGuiCol_NavCursor]            = p.accent;
}

} // namespace aeroui

#endif // AEROS_UI_THEME_H
