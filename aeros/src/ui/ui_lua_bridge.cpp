#include <imgui.h>

#include <iostream>
#include <string>
#include <cstdio>
#include <cmath>
#include <algorithm>
#include <chrono>
#include <sstream>
#include <fstream>
#include <vector>
#include <thread>

#include "globals.h"
#include "thermal_lbm.h"
#include "settings_store.h"
#include "version.h"
#include "debug_log.h"
#include "timelapse.h"
#include "vulkan_renderer.h"
#include "stl_loader.h"
#include "model.h"
#include "streamlines.h"
#include "voxel_grid.h"
#include "mem_budget.h"
#include "atmosphere.h"
#include "test_mode.h"
#include "lbm.h"
#include "phys_sim.h"
#include "forces.h"
#include "flow_field.h"
#include "ui.h"
#include "lang.h"
#include "cae_ui.h"
#include "aero_ui_theme.h"
#include "aero_ui_widgets.h"
#include "aero_workbench.h"
#include "start_screen.h"
#include "recent_files.h"
#include "drop_files.h"
#include "fsr.h"
#include "framegen.h"
#include "interesting.h"
#include "lite_config.h"
#include "camera_benchmark.h"
#include "aeros_ui/aeros_ui_lua.h"
#include "vtk_export.h"
#include "aero_polar.h"
#include "ui/ui_internal.h"

namespace aeros_ui_int {

// AerosLuaUI bridge (Lua 5.4.7 user-customizable menus & presets)
// =====================================================
class ImGuiLuaUIBackend final : public aerosui::LuaUIBackend {
public:
    void text(const char* s) override { ImGui::TextUnformatted(s ? s : ""); }
    void textDisabled(const char* s) override { ImGui::TextDisabled("%s", s ? s : ""); }
    void textColored(float r, float g, float b, float a, const char* s) override {
        ImGui::TextColored(ImVec4(r, g, b, a), "%s", s ? s : "");
    }
    void separator() override { ImGui::Separator(); }
    void sameLine() override { ImGui::SameLine(); }
    void spacing() override { ImGui::Spacing(); }
    bool section(const char* label, bool defaultOpen) override {
        return ImGui::CollapsingHeader(label ? label : "##sec",
                                       defaultOpen ? ImGuiTreeNodeFlags_DefaultOpen : 0);
    }
    bool button(const char* label) override { return ImGui::Button(label ? label : ""); }
    bool smallButton(const char* label) override { return ImGui::SmallButton(label ? label : ""); }
    bool checkbox(const char* label, bool* v) override { return ImGui::Checkbox(label ? label : "", v); }
    bool sliderFloat(const char* label, float* v, float mn, float mx, const char* fmt) override {
        return ImGui::SliderFloat(label ? label : "", v, mn, mx, fmt ? fmt : "%.3f");
    }
    bool sliderInt(const char* label, int* v, int mn, int mx) override {
        return ImGui::SliderInt(label ? label : "", v, mn, mx);
    }
    bool combo(const char* label, int* idx, const std::vector<std::string>& items) override {
        if (items.empty()) return false;
        std::vector<const char*> ptrs;
        ptrs.reserve(items.size());
        for (const auto& s : items) ptrs.push_back(s.c_str());
        return ImGui::Combo(label ? label : "", idx, ptrs.data(), (int)ptrs.size());
    }
    bool beginMenu(const char* label) override { return ImGui::BeginMenu(label ? label : ""); }
    void endMenu() override { ImGui::EndMenu(); }
    bool menuItem(const char* label, const char* shortcut, bool selected, bool enabled) override {
        return ImGui::MenuItem(label ? label : "", shortcut, selected, enabled);
    }
    void setTooltip(const char* s) override {
        if (ImGui::IsItemHovered() && s) ImGui::SetTooltip("%s", s);
    }
    void plotLines(const char* label, const float* values, int count, float height) override {
        if (values && count > 0) {
            ImGui::PlotLines(label ? label : "##plot", values, count, 0, nullptr,
                             FLT_MAX, FLT_MAX, ImVec2(-1.0f, height > 10.0f ? height : 60.0f));
        }
    }
    bool beginTable(const char* id, int columns, bool border) override {
        ImGuiTableFlags fl = ImGuiTableFlags_RowBg | (border ? ImGuiTableFlags_Borders : 0);
        return ImGui::BeginTable(id ? id : "##luatbl", columns > 0 ? columns : 1, fl);
    }
    void tableSetupColumn(const char* label, float width) override {
        ImGui::TableSetupColumn(label ? label : "", width > 0.0f ? ImGuiTableColumnFlags_WidthFixed : 0, width);
    }
    void tableHeadersRow() override { ImGui::TableHeadersRow(); }
    void tableNextRow() override { ImGui::TableNextRow(); }
    bool tableNextColumn() override { return ImGui::TableNextColumn(); }
    void endTable() override { ImGui::EndTable(); }
};

static const char* kEmbeddedFallbackLuaMenu = R"LUA(
function on_draw_menu()
    if ui.beginMenu("Quick Presets") then
        if ui.menuItem("City Cruise (50 km/h)") then
            aeros.set("flowSpeed", 13.89)
            aeros.action("streamlines_rebuild")
        end
        if ui.menuItem("Highway (130 km/h)") then
            aeros.set("flowSpeed", 36.11)
            aeros.action("streamlines_rebuild")
        end
        if ui.menuItem("Hypercar Max (500 km/h)") then
            aeros.set("flowSpeed", 138.89)
            aeros.action("streamlines_rebuild")
        end
        ui.endMenu()
    end
    ui.separator()
    if ui.menuItem("Reload Lua UI", "Ctrl+F9") then
        aeros.action("reload_lua")
    end
end

function on_draw_panel()
    local info = aeros.info()
    ui.text(string.format("Aeros %s | %.0f FPS | LBM %s", info.version or "?", info.fps or 0,
        info.lbm_enabled and "ON" or "OFF"))
    ui.settingSlider("flowSpeed", "Flow Speed (m/s)", 0.0, 150.0, "%.2f")
    ui.settingCheckbox("aeroShowSlice", "Show CFD Slice")
    ui.sameLine()
    ui.settingCheckbox("showStreamlines", "Show Streamlines")
end
)LUA";

aerosui::LuaUIEngine& luaUiEngine() {
    static aerosui::LuaUIEngine eng;
    return eng;
}

void loadEmbeddedFallbackLuaMenu() {
    luaUiEngine().loadString(kEmbeddedFallbackLuaMenu, "embedded_user_menu.lua");
}

ImGuiLuaUIBackend& luaUiBackend() {
    static ImGuiLuaUIBackend be;
    return be;
}

void reloadLuaUiScript() {
    aerosui::LuaUIEngine& eng = luaUiEngine();
    static const char* kCandidates[] = {
        "scripts/ui/user_menu.lua",
        "../scripts/ui/user_menu.lua",
        "../../scripts/ui/user_menu.lua",
        "user_menu.lua"
    };
    for (const char* p : kCandidates) {
        std::ifstream f(p);
        if (f.good()) {
            f.close();
            if (eng.loadFile(p)) {
                debugLogAction("LuaUI", "loaded %s", p);
            } else {
                debugLogAction("LuaUI", "script error in %s: %s", p, eng.lastError().c_str());
            }
            return;
        }
    }
    eng.loadString(kEmbeddedFallbackLuaMenu, "embedded_user_menu.lua");
}

void ensureLuaUiInitialized() {
    static bool s_inited = false;
    if (s_inited) return;
    s_inited = true;

    aerosui::LuaUIEngine& eng = luaUiEngine();
    eng.setBackend(&luaUiBackend());

    aerosui::LuaEngineBridge br;
    br.findSetting = [](const std::string& key, aerosui::SettingDesc& out) -> bool {
        const Setting* s = settingsFind(key);
        if (!s) return false;
        out.key = s->key;
        out.kind = s->kind;
        out.val = s->get();
        out.mn = s->mn;
        out.mx = s->mx;
        out.def = s->def;
        return true;
    };
    br.setSetting = [](const std::string& key, double value, double* clampedOut) -> bool {
        const Setting* s = settingsFind(key);
        if (!s) return false;
        const double c = settingsClamp(*s, value);
        s->set(c);
        if (key == "aeroShowSlice") showSlicePlane = aeroShowSlice;
        if (clampedOut) *clampedOut = c;
        return true;
    };
    br.listSettings = [](std::vector<aerosui::SettingDesc>& out) {
        const auto& tab = settingsTable();
        out.clear();
        out.reserve(tab.size());
        for (const Setting& s : tab) {
            aerosui::SettingDesc d;
            d.key = s.key; d.kind = s.kind; d.val = s.get();
            d.mn = s.mn; d.mx = s.mx; d.def = s.def;
            out.push_back(std::move(d));
        }
    };
    br.runAction = [](const std::string& act) {
        if (act == "lbm_toggle") {
            if (lbmParams.enabled) {
                shutdownLBM();
                lbmParams.enabled = false;
            } else {
                lbmActivateWithPrecompute(8);
            }
            computeStreamlines();
        } else if (act == "lbm_step") {
            if (lbmParams.enabled && lbmInitialized) stepLBMCPU(1);
        } else if (act == "lbm_reset") {
            if (lbmInitialized) shutdownLBM();
            lbmActivateWithPrecompute(8);
            computeStreamlines();
        } else if (act == "streamlines_rebuild") {
            computeStreamlines();
            updateVertexColors();
        } else if (act == "reset_settings") {
            settingsResetDefaults();
        } else if (act == "reload_lua") {
            reloadLuaUiScript();
        } else if (act == "theme_dark") {
            uiTheme = aeroui::ThemeGraphiteDark;
            uiLayoutState().theme = uiTheme;
            aeroui::applyTheme(uiTheme);
            bgColor = aeroui::themePalette(uiTheme).suggestedViewportBg;
        } else if (act == "theme_light") {
            uiTheme = aeroui::ThemeParaViewLight;
            uiLayoutState().theme = uiTheme;
            aeroui::applyTheme(uiTheme);
            bgColor = aeroui::themePalette(uiTheme).suggestedViewportBg;
        } else if (act == "theme_toggle") {
            uiTheme = (uiTheme == aeroui::ThemeGraphiteDark)
                          ? aeroui::ThemeParaViewLight : aeroui::ThemeGraphiteDark;
            uiLayoutState().theme = uiTheme;
            aeroui::applyTheme(uiTheme);
            bgColor = aeroui::themePalette(uiTheme).suggestedViewportBg;
        } else if (act == "open_lua_panel") {
            uiLayoutState().workspace = 0;
            uiLayoutState().propsPanel = true;
            uiSelectedLeaf = 26;
        }
    };
    br.getInfo = []() -> aerosui::EngineInfoSnapshot {
        aerosui::EngineInfoSnapshot inf;
        inf.version = AEROS_VERSION_STRING;
        inf.lbmEnabled = lbmParams.enabled;
        inf.lbmInitialized = lbmInitialized;
        inf.lbmStep = lbmCurrentStep;
        const float q = 0.5f * airDensity * flowSpeed * flowSpeed;
        if (q > 1e-6f && aeroRefArea > 1e-6f) {
            inf.lbmCd = dragMagnitude / (q * aeroRefArea);
            inf.lbmCl = liftMagnitude / (q * aeroRefArea);
        }
        inf.fps = (deltaTime > 1e-6f) ? (1.0f / deltaTime) : 0.0f;
        inf.modelLoaded = !g_vertices.empty();
        inf.vertexCount = modelVertexCount;
        return inf;
    };
    br.probePoint = [](float x, float y, float z) -> aerosui::ProbeSample {
        aerosui::ProbeSample s{};
        const glm::vec3 pos(x, y, z);
        const glm::vec3 v = computeVelocityFieldCPU(pos, flowParams);
        s.vx = v.x; s.vy = v.y; s.vz = v.z;
        s.speed = glm::length(v);
        s.solid = (lbmParams.enabled && lbmInitialized && isLBMSolidWorld(pos));
        const float q = 0.5f * airDensity * flowSpeed * flowSpeed;
        if (lbmParams.enabled && lbmInitialized) {
            s.pressurePa = getLBMPressureWorld(pos);
            s.vorticity = getLBMVorticityWorld(pos);
        } else {
            const float uInf2 = flowSpeed * flowSpeed;
            s.pressurePa = 0.5f * airDensity * (uInf2 - s.speed * s.speed);
        }
        s.cp = (q > 1e-6f) ? (s.pressurePa / q) : 0.0f;
        s.mach = (speedOfSound > 1.0f) ? (s.speed / speedOfSound) : 0.0f;
        return s;
    };
    br.logInfo = [](const std::string& msg) {
        debugLogAction("LuaUI", "%s", msg.c_str());
    };
    eng.setBridge(std::move(br));
    reloadLuaUiScript();

    caeLuaMenuHook() = []() {
        aerosui::LuaUIEngine& e = luaUiEngine();
        if (e.hasError()) {
            ImGui::TextColored(aeroui::themePalette(uiTheme).errCol, "Lua error: %s", e.lastError().c_str());
            if (ImGui::MenuItem("Reload Lua UI", "Ctrl+F9")) reloadLuaUiScript();
            return;
        }
        e.callDrawMenu();
    };
}


} // namespace aeros_ui_int
