#ifndef AEROS_UI_INTERNAL_H
#define AEROS_UI_INTERNAL_H
// =====================================================
// Внутренние точки входа подмодулей интерфейса (aeros/src/ui/*).
// =====================================================
#include <imgui.h>
#include <vector>
#include "timelapse.h"
#include "aero_ui_theme.h"
#include "aeros_ui/aeros_ui_lua.h"

namespace aeros_ui_int {

// Lua UI bridge (ui_lua_bridge.cpp)
aerosui::LuaUIEngine& luaUiEngine();
void loadEmbeddedFallbackLuaMenu();
void reloadLuaUiScript();
void ensureLuaUiInitialized();

// Physics timelapse (ui_timelapse.cpp)
float tlValResidual(const TLFrame& f);
float tlValLiftY(const TLFrame& f);
float tlValLbmAnomaly(const TLFrame& f);
void drawTLChart(const char* label, float (*get)(const TLFrame&), ImU32 color, float height);
void drawTLFieldSlice(const std::vector<unsigned char>& field, float lo, float hi,
                      int axis, const char* title, float cellPx = 4.0f);
void drawTimelapsePanel();
void drawTimelapseWindow();

// Shared helper (ui.cpp)
void saveRendererSetting(const char* value);

// Property panels for workspace "Model" (ui_panels_*.cpp)
void drawModelSetupPanels(const aeroui::ThemePalette& pal);
void drawModelVizPanels(const aeroui::ThemePalette& pal, float uiFontScale);
void drawModelSolverPanels(const aeroui::ThemePalette& pal);

} // namespace aeros_ui_int

#endif // AEROS_UI_INTERNAL_H
