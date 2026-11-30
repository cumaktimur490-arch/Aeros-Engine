// ============================================================================
// Headless test suite for standalone C++17 AerosUI + embedded Lua 5.4.7
// Compiles and links WITHOUT Dear ImGui, GLFW, OpenGL, or Vulkan!
// ============================================================================

#include "aeros_ui/aeros_ui.h"
#include "aeros_ui/aeros_ui_lua.h"

#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <limits>
#include <map>
#include <string>
#include <thread>
#include <vector>

static int g_checks = 0;
static int g_fail = 0;

static void check(bool cond, const char* msg) {
    ++g_checks;
    if (!cond) {
        ++g_fail;
        std::printf("FAIL: %s\n", msg);
    }
}

int main() {
    std::printf("=== AerosUI Core + Lua 5.4.7 Headless Suite ===\n");

    // ------------------------------------------------------------------------
    // 1. FontAtlas & 19 Carbon PNG icons (built-in 5x7 fallback font, no TTF)
    // ------------------------------------------------------------------------
    aerosui::Context ctx;
    check(ctx.init(nullptr, 15.0f), "Context::init succeeds with fallback 5x7 font");
    check(ctx.atlas.width >= 256 && ctx.atlas.height >= 128, "Atlas dimensions valid");
    check(ctx.atlas.rgbaPixels.size() ==
          static_cast<size_t>(ctx.atlas.width) * ctx.atlas.height * 4,
          "Atlas RGBA pixel buffer matches width*height*4");
    check(ctx.atlas.findGlyph('A') != nullptr && ctx.atlas.findGlyph('9') != nullptr,
          "Fallback glyphs cover ASCII printable characters");

    int validIcons = 0;
    for (int i = 0; i < 19; ++i) {
        const aerosui::IconRect& ir = ctx.atlas.icon(i);
        if (ir.valid && ir.uv0.x >= 0.0f && ir.uv1.x <= 1.0f &&
            ir.uv0.y >= 0.0f && ir.uv1.y <= 1.0f &&
            ir.uv1.x > ir.uv0.x && ir.uv1.y > ir.uv0.y) {
            ++validIcons;
        }
    }
    check(validIcons == 19, "All 19 Carbon 32x32 PNG icon slots packed into atlas");

    const aerosui::Vec2 ts = ctx.atlas.calcTextSize("Aeros CFD 500 km/h");
    check(ts.x > 40.0f && ts.y > 10.0f, "calcTextSize returns positive dimensions");

    // ------------------------------------------------------------------------
    // 2. Theme palettes (Dark + Light)
    // ------------------------------------------------------------------------
    ctx.setTheme(0);
    const aerosui::Color32 darkBg = ctx.theme.bgWindow;
    ctx.setTheme(1);
    const aerosui::Color32 lightBg = ctx.theme.bgWindow;
    check(darkBg != lightBg, "Dark and Light themes produce distinct palettes");
    ctx.setTheme(0);

    // ------------------------------------------------------------------------
    // 3. Immediate-mode Frame + Input Interaction + DrawList Verification
    // ------------------------------------------------------------------------
    bool cbVal = false;
    float sliderVal = 25.0f;
    int intVal = 128;
    int comboIdx = 0;
    const char* comboItems[] = {"Rainbow", "Viridis", "Turbo", "Coolwarm"};
    char textBuf[64] = "Car.stl";
    bool btnClicked = false;

    // Frame 1: layout & record button rectangle position
    ctx.input.newFrame(1.0f / 60.0f, {1280.0f, 720.0f}, 0.016);
    ctx.beginFrame(1.0f / 60.0f, {1280.0f, 720.0f}, 0.016);

    if (ctx.beginMenuBar({0.0f, 0.0f, 1280.0f, 26.0f})) {
        if (ctx.beginMenu("File")) {
            ctx.menuItem("Open STL", "Ctrl+O");
            ctx.endMenu();
        }
        ctx.endMenuBar();
    }

    aerosui::Vec2 btnPos{0.0f, 0.0f};
    if (ctx.beginPanel("Properties", {10.0f, 32.0f, 340.0f, 600.0f})) {
        ctx.text("Speed: %.1f m/s", sliderVal);
        ctx.separator();
        btnPos = ctx.getCursorScreenPos();
        if (ctx.button("Run Solver", {140.0f, 28.0f})) btnClicked = true;
        ctx.sameLine();
        ctx.iconButton("play", 0, "Play", true);
        ctx.checkbox("Show Slice", &cbVal);
        ctx.sliderFloat("Flow Speed", &sliderVal, 0.0f, 150.0f, "%.1f");
        ctx.sliderInt("Slice Res", &intVal, 24, 192);
        ctx.combo("Color Map", &comboIdx, comboItems, 4);
        ctx.inputText("Model", textBuf, sizeof(textBuf));
        if (ctx.collapsingHeader("Table", true)) {
            if (ctx.beginTable("##tbl", 2, true)) {
                ctx.tableSetupColumn("Metric", 120.0f);
                ctx.tableSetupColumn("Value", 120.0f);
                ctx.tableHeadersRow();
                ctx.tableNextRow();
                ctx.tableNextColumn(); ctx.textUnformatted("Cd");
                ctx.tableNextColumn(); ctx.textUnformatted("0.312");
                ctx.endTable();
            }
        }
        ctx.endPanel();
    }
    ctx.endFrame();

    check(!ctx.bgDraw.vtx.empty() && !ctx.bgDraw.idx.empty() && !ctx.bgDraw.cmds.empty(),
          "DrawList emits vertices, indices, and draw commands");
    check(!btnClicked, "Button does not click when mouse is outside");

    bool allFinite = true;
    for (const auto& v : ctx.bgDraw.vtx) {
        if (!std::isfinite(v.x) || !std::isfinite(v.y) ||
            !std::isfinite(v.u) || !std::isfinite(v.v)) {
            allFinite = false;
            break;
        }
    }
    check(allFinite, "All DrawList vertices have finite coordinates and UVs");

    // Frame 2: simulate mouse click inside "Run Solver" button
    ctx.input.newFrame(1.0f / 60.0f, {1280.0f, 720.0f}, 0.032);
    ctx.input.feedMousePos(btnPos.x + 20.0f, btnPos.y + 12.0f);
    ctx.input.feedMouseButton(0, true, 0.032);
    ctx.beginFrame(1.0f / 60.0f, {1280.0f, 720.0f}, 0.032);
    if (ctx.beginPanel("Properties", {10.0f, 32.0f, 340.0f, 600.0f})) {
        ctx.text("Speed: %.1f m/s", sliderVal);
        ctx.separator();
        if (ctx.button("Run Solver", {140.0f, 28.0f})) btnClicked = true;
        ctx.endPanel();
    }
    ctx.endFrame();
    ctx.input.feedMouseButton(0, false, 0.048);
    check(btnClicked, "Simulated mouse click activates AerosUI button");

    // ------------------------------------------------------------------------
    // 4. Lua 5.4.7 Bridge: Settings clamping, NaN guard, Sandboxing, Error isolation
    // ------------------------------------------------------------------------
    struct MockSetting { int kind; double val, mn, mx, def; };
    std::map<std::string, MockSetting> settings = {
        {"flowSpeed",           {2, 2.0,   0.0,   1000.0, 2.0}},
        {"flowAzimuth",         {2, 0.0,  -360.0, 360.0,  0.0}},
        {"flowElevation",       {2, 0.0,  -89.0,  89.0,   0.0}},
        {"aeroSliceResolution", {1, 128.0, 24.0,  192.0,  128.0}},
        {"aeroShowSlice",       {0, 0.0,   0.0,   1.0,    0.0}},
        {"showStreamlines",     {0, 1.0,   0.0,   1.0,    1.0}},
    };
    std::vector<std::string> actions;
    std::vector<std::string> logs;

    aerosui::StandaloneLuaUIBackend luaBackend(ctx);
    aerosui::LuaUIEngine lua;
    lua.setBackend(&luaBackend);

    aerosui::LuaEngineBridge br;
    br.findSetting = [&](const std::string& key, aerosui::SettingDesc& out) -> bool {
        auto it = settings.find(key);
        if (it == settings.end()) return false;
        out.key = key;
        out.kind = it->second.kind;
        out.val = it->second.val;
        out.mn = it->second.mn;
        out.mx = it->second.mx;
        out.def = it->second.def;
        return true;
    };
    br.setSetting = [&](const std::string& key, double val, double* clampedOut) -> bool {
        auto it = settings.find(key);
        if (it == settings.end()) return false;
        double c = val;
        if (!(c == c)) c = it->second.def;
        if (c < it->second.mn) c = it->second.mn;
        if (c > it->second.mx) c = it->second.mx;
        it->second.val = c;
        if (clampedOut) *clampedOut = c;
        return true;
    };
    br.listSettings = [&](std::vector<aerosui::SettingDesc>& out) {
        out.clear();
        for (const auto& kv : settings) {
            out.push_back({kv.first, kv.second.kind, kv.second.val,
                           kv.second.mn, kv.second.mx, kv.second.def});
        }
    };
    br.runAction = [&](const std::string& a) { actions.push_back(a); };
    br.getInfo = [&]() {
        aerosui::EngineInfoSnapshot inf;
        inf.version = "1.45.0";
        inf.lbmEnabled = true;
        inf.lbmStep = 42;
        inf.lbmCd = 0.295f;
        inf.lbmCl = -0.041f;
        inf.fps = 60.0f;
        return inf;
    };
    br.probePoint = [&](float x, float y, float z) {
        aerosui::ProbeSample s;
        s.vx = 30.0f + x * 0.5f;
        s.vy = y * 0.1f;
        s.vz = z * 0.1f;
        s.speed = std::sqrt(s.vx * s.vx + s.vy * s.vy + s.vz * s.vz);
        s.pressurePa = 120.0f;
        s.cp = 0.22f;
        s.vorticity = 4.5f;
        s.mach = s.speed / 340.3f;
        return s;
    };
    br.logInfo = [&](const std::string& m) { logs.push_back(m); };
    lua.setBridge(std::move(br));

    // Test sandbox + clamping + NaN rejection
    const char* sandboxTestScript = R"LUA(
        sandbox_ok = (os == nil and io == nil and package == nil and debug == nil and dofile == nil and loadfile == nil)
        local ok1, c1 = aeros.set("flowSpeed", 99999.0)
        local ok2, c2 = aeros.set("flowSpeed", -50.0)
        local ok3, c3 = aeros.set("flowSpeed", 0.0 / 0.0)
        aeros.set("flowSpeed", 138.89)
        aeros.action("streamlines_rebuild")
        local pr = aeros.probe(2.0, 0.0, 0.0)
        aeros.log("sandbox=" .. tostring(sandbox_ok) .. " c1=" .. tostring(c1) .. " c2=" .. tostring(c2) .. " c3=" .. tostring(c3) .. " pv=" .. string.format("%.1f", pr.vx))
        function on_draw_menu()
            if ui.beginMenu("Presets") then
                ui.menuItem("Hypercar")
                ui.endMenu()
            end
        end
        function on_draw_panel()
            ui.text("Lua panel OK")
            ui.settingSlider("flowSpeed", "Flow Speed", 0.0, 150.0, "%.2f")
            ui.settingCheckbox("aeroShowSlice", "Show Slice")
            if ui.beginTable("##ltbl", 2, true) then
                ui.tableSetupColumn("K", 80)
                ui.tableSetupColumn("V", 80)
                ui.tableHeadersRow()
                ui.tableNextRow()
                ui.tableNextColumn(); ui.text("Mach")
                ui.tableNextColumn(); ui.text(string.format("%.3f", pr.mach))
                ui.endTable()
            end
            ui.plotLines("Speed", {10.0, 20.0, 31.0, 25.0}, 40)
        end
    )LUA";

    check(lua.loadString(sandboxTestScript, "sandbox_test.lua"),
          "Sandbox & clamping test script compiles and runs");
    check(!logs.empty() && logs.back().find("sandbox=true") != std::string::npos,
          "Lua VM excludes os/io/package/debug/dofile/loadfile");
    check(!logs.empty() && logs.back().find("c1=1000") != std::string::npos &&
          logs.back().find("c2=0") != std::string::npos &&
          logs.back().find("c3=2") != std::string::npos &&
          logs.back().find("pv=31.0") != std::string::npos,
          "aeros.set clamps out-of-range values, rejects NaN, and aeros.probe returns flow sample");
    check(std::fabs(settings["flowSpeed"].val - 138.89) < 1e-4,
          "Valid Lua aeros.set updates bound setting");
    check(!actions.empty() && actions[0] == "streamlines_rebuild",
          "aeros.action invokes engine action bridge");

    // Draw Lua menu & panel inside standalone AerosUI context (zero ImGui!)
    ctx.input.newFrame(1.0f / 60.0f, {1280.0f, 720.0f}, 0.064);
    ctx.beginFrame(1.0f / 60.0f, {1280.0f, 720.0f}, 0.064);
    if (ctx.beginMenuBar({0.0f, 0.0f, 1280.0f, 26.0f})) {
        check(lua.callDrawMenu(), "Lua on_draw_menu succeeds inside standalone AerosUI");
        ctx.endMenuBar();
    }
    if (ctx.beginPanel("LuaPanel", {10.0f, 32.0f, 360.0f, 500.0f})) {
        check(lua.callDrawPanel(), "Lua on_draw_panel succeeds inside standalone AerosUI");
        ctx.endPanel();
    }
    ctx.endFrame();

    // Load real repository scripts/ui/user_menu.lua
    check(lua.loadFile("../../scripts/ui/user_menu.lua"),
          "Real ../../scripts/ui/user_menu.lua loads cleanly");
    ctx.input.newFrame(1.0f / 60.0f, {1280.0f, 720.0f}, 0.080);
    ctx.beginFrame(1.0f / 60.0f, {1280.0f, 720.0f}, 0.080);
    if (ctx.beginMenuBar({0.0f, 0.0f, 1280.0f, 26.0f})) {
        check(lua.callDrawMenu(), "user_menu.lua on_draw_menu runs cleanly");
        ctx.endMenuBar();
    }
    if (ctx.beginPanel("UserLua", {10.0f, 32.0f, 360.0f, 500.0f})) {
        check(lua.callDrawPanel(), "user_menu.lua on_draw_panel runs cleanly");
        ctx.endPanel();
    }
    ctx.endFrame();

    // Error isolation: syntax error & runtime error must not crash
    check(!lua.loadString("function broken(", "bad_syntax.lua"),
          "Syntax error returns false cleanly");
    check(lua.hasError() && !lua.lastError().empty(),
          "Syntax error records diagnostic message");

    check(lua.loadString("function on_draw_panel() error('boom') end", "bad_runtime.lua"),
          "Runtime-error script loads cleanly");
    ctx.input.newFrame(1.0f / 60.0f, {1280.0f, 720.0f}, 0.096);
    ctx.beginFrame(1.0f / 60.0f, {1280.0f, 720.0f}, 0.096);
    if (ctx.beginPanel("BrokenLua", {10.0f, 32.0f, 360.0f, 500.0f})) {
        check(!lua.callDrawPanel(), "Runtime error in on_draw_panel caught by lua_pcall");
        ctx.endPanel();
    }
    ctx.endFrame();
    check(lua.hasError() && lua.lastError().find("boom") != std::string::npos,
          "Runtime error captures error string without crashing");

    // Hot-reload recovery
    check(lua.loadFile("../../scripts/ui/user_menu.lua"),
          "Reloading valid user_menu.lua clears error state");
    check(!lua.hasError(), "Error cleared after successful reload");

    // Auto-reload polling test using a temp Lua file on disk
    {
        const char* tmpLua = "/tmp/aeros_auto_reload_test.lua";
        {
            std::FILE* f = std::fopen(tmpLua, "w");
            if (f) { std::fputs("aeros.log('auto_v1')\n", f); std::fclose(f); }
        }
        check(lua.loadFile(tmpLua), "Temp Lua script loads for auto-reload test");
        bool relOk = false;
        check(!lua.pollAutoReload(10.0, &relOk), "pollAutoReload skips unchanged file");
        // Overwrite with slightly newer mtime
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
        {
            std::FILE* f = std::fopen(tmpLua, "w");
            if (f) { std::fputs("aeros.log('auto_v2')\n", f); std::fclose(f); }
        }
        const bool reloaded = lua.pollAutoReload(11.0, &relOk);
        check(reloaded && relOk, "pollAutoReload detects file edit and reloads cleanly");
        check(!logs.empty() && logs.back() == "auto_v2",
              "Auto-reloaded script executes updated code");
        std::remove(tmpLua);
    }

    std::printf("AerosUI headless: %d/%d checks passed\n", g_checks - g_fail, g_checks);
    return (g_fail == 0) ? 0 : 1;
}
