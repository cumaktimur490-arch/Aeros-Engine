// ============================================================================
// AerosLuaUI — Lua 5.4.7 sandboxed UI engine implementation
// ============================================================================

#include "aeros_ui_lua.h"

extern "C" {
#include "../../../libs/lua/lua.h"
#include "../../../libs/lua/lauxlib.h"
#include "../../../libs/lua/lualib.h"
}

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <sstream>

namespace aerosui {

static const char* kRegEngineKey = "AerosLuaUIEngine";

static LuaUIEngine* getEngine(lua_State* L) {
    lua_getfield(L, LUA_REGISTRYINDEX, kRegEngineKey);
    auto* eng = static_cast<LuaUIEngine*>(lua_touserdata(L, -1));
    lua_pop(L, 1);
    return eng;
}

static long long queryFileMtimeNs(const std::string& path) {
    if (path.empty()) return 0;
    std::error_code ec;
    auto ft = std::filesystem::last_write_time(path, ec);
    if (ec) return 0;
    return static_cast<long long>(ft.time_since_epoch().count());
}

// ============================================================================
// aeros.* API (sandboxed access to settingsRegistry, actions, info, probe, log)
// ============================================================================
static int l_aeros_get(lua_State* L) {
    auto* eng = getEngine(L);
    const char* key = luaL_checkstring(L, 1);
    if (!eng || !eng->bridge().findSetting) {
        lua_pushnil(L);
        return 1;
    }
    SettingDesc sd;
    if (!eng->bridge().findSetting(key, sd)) {
        lua_pushnil(L);
        return 1;
    }
    if (sd.kind == 0) {
        lua_pushboolean(L, sd.val > 0.5 ? 1 : 0);
    } else if (sd.kind == 1) {
        lua_pushinteger(L, static_cast<lua_Integer>(std::llround(sd.val)));
    } else {
        lua_pushnumber(L, sd.val);
    }
    return 1;
}

static int l_aeros_set(lua_State* L) {
    auto* eng = getEngine(L);
    const char* key = luaL_checkstring(L, 1);
    double val = 0.0;
    if (lua_isboolean(L, 2)) {
        val = lua_toboolean(L, 2) ? 1.0 : 0.0;
    } else {
        val = static_cast<double>(luaL_checknumber(L, 2));
    }
    if (!eng || !eng->bridge().setSetting) {
        lua_pushboolean(L, 0);
        return 1;
    }
    double clamped = val;
    const bool ok = eng->bridge().setSetting(key, val, &clamped);
    lua_pushboolean(L, ok ? 1 : 0);
    lua_pushnumber(L, clamped);
    return 2;
}

static int l_aeros_keys(lua_State* L) {
    auto* eng = getEngine(L);
    lua_newtable(L);
    if (!eng || !eng->bridge().listSettings) return 1;
    std::vector<SettingDesc> list;
    eng->bridge().listSettings(list);
    int idx = 1;
    for (const auto& sd : list) {
        lua_newtable(L);
        lua_pushstring(L, sd.key.c_str()); lua_setfield(L, -2, "key");
        lua_pushinteger(L, sd.kind);       lua_setfield(L, -2, "kind");
        lua_pushnumber(L, sd.val);         lua_setfield(L, -2, "val");
        lua_pushnumber(L, sd.mn);          lua_setfield(L, -2, "min");
        lua_pushnumber(L, sd.mx);          lua_setfield(L, -2, "max");
        lua_pushnumber(L, sd.def);         lua_setfield(L, -2, "def");
        lua_rawseti(L, -2, idx++);
    }
    return 1;
}

static int l_aeros_action(lua_State* L) {
    auto* eng = getEngine(L);
    const char* act = luaL_checkstring(L, 1);
    if (eng && eng->bridge().runAction) {
        eng->bridge().runAction(act);
    }
    return 0;
}

static int l_aeros_info(lua_State* L) {
    auto* eng = getEngine(L);
    EngineInfoSnapshot info{};
    if (eng && eng->bridge().getInfo) info = eng->bridge().getInfo();
    lua_newtable(L);
    lua_pushstring(L, info.version.c_str()); lua_setfield(L, -2, "version");
    lua_pushboolean(L, info.lbmEnabled);     lua_setfield(L, -2, "lbm_enabled");
    lua_pushboolean(L, info.lbmInitialized); lua_setfield(L, -2, "lbm_initialized");
    lua_pushinteger(L, info.lbmStep);        lua_setfield(L, -2, "lbm_step");
    lua_pushnumber(L, info.lbmCd);           lua_setfield(L, -2, "lbm_cd");
    lua_pushnumber(L, info.lbmCl);           lua_setfield(L, -2, "lbm_cl");
    lua_pushnumber(L, info.fps);             lua_setfield(L, -2, "fps");
    lua_pushboolean(L, info.modelLoaded);    lua_setfield(L, -2, "model_loaded");
    lua_pushinteger(L, info.vertexCount);    lua_setfield(L, -2, "vertex_count");
    return 1;
}

static int l_aeros_probe(lua_State* L) {
    auto* eng = getEngine(L);
    const float x = static_cast<float>(luaL_optnumber(L, 1, 0.0));
    const float y = static_cast<float>(luaL_optnumber(L, 2, 0.0));
    const float z = static_cast<float>(luaL_optnumber(L, 3, 0.0));
    ProbeSample s{};
    if (eng && eng->bridge().probePoint) s = eng->bridge().probePoint(x, y, z);
    lua_newtable(L);
    lua_pushnumber(L, s.vx);         lua_setfield(L, -2, "vx");
    lua_pushnumber(L, s.vy);         lua_setfield(L, -2, "vy");
    lua_pushnumber(L, s.vz);         lua_setfield(L, -2, "vz");
    lua_pushnumber(L, s.speed);      lua_setfield(L, -2, "speed");
    lua_pushnumber(L, s.pressurePa); lua_setfield(L, -2, "p");
    lua_pushnumber(L, s.cp);         lua_setfield(L, -2, "cp");
    lua_pushnumber(L, s.vorticity);  lua_setfield(L, -2, "vort");
    lua_pushnumber(L, s.mach);       lua_setfield(L, -2, "mach");
    lua_pushboolean(L, s.solid);     lua_setfield(L, -2, "solid");
    return 1;
}

static int l_aeros_log(lua_State* L) {
    auto* eng = getEngine(L);
    const char* msg = luaL_checkstring(L, 1);
    if (eng && eng->bridge().logInfo) eng->bridge().logInfo(msg);
    return 0;
}

// ============================================================================
// ui.* API
// ============================================================================
static LuaUIBackend* reqBackend(lua_State* L) {
    auto* eng = getEngine(L);
    return eng ? eng->backend() : nullptr;
}

static int l_ui_text(lua_State* L) {
    if (auto* b = reqBackend(L)) b->text(luaL_checkstring(L, 1));
    return 0;
}

static int l_ui_textDisabled(lua_State* L) {
    if (auto* b = reqBackend(L)) b->textDisabled(luaL_checkstring(L, 1));
    return 0;
}

static int l_ui_textColored(lua_State* L) {
    const float r = static_cast<float>(luaL_checknumber(L, 1));
    const float g = static_cast<float>(luaL_checknumber(L, 2));
    const float bl = static_cast<float>(luaL_checknumber(L, 3));
    const float a = static_cast<float>(luaL_optnumber(L, 4, 1.0));
    const char* s = luaL_checkstring(L, 5);
    if (auto* b = reqBackend(L)) b->textColored(r, g, bl, a, s);
    return 0;
}

static int l_ui_separator(lua_State* L) {
    if (auto* b = reqBackend(L)) b->separator();
    return 0;
}

static int l_ui_sameLine(lua_State* L) {
    if (auto* b = reqBackend(L)) b->sameLine();
    return 0;
}

static int l_ui_spacing(lua_State* L) {
    if (auto* b = reqBackend(L)) b->spacing();
    return 0;
}

static int l_ui_section(lua_State* L) {
    const char* lbl = luaL_checkstring(L, 1);
    const bool defOpen = lua_isnoneornil(L, 2) ? true : (lua_toboolean(L, 2) != 0);
    bool open = false;
    if (auto* b = reqBackend(L)) open = b->section(lbl, defOpen);
    lua_pushboolean(L, open ? 1 : 0);
    return 1;
}

static int l_ui_button(lua_State* L) {
    const char* lbl = luaL_checkstring(L, 1);
    bool clicked = false;
    if (auto* b = reqBackend(L)) clicked = b->button(lbl);
    lua_pushboolean(L, clicked ? 1 : 0);
    return 1;
}

static int l_ui_smallButton(lua_State* L) {
    const char* lbl = luaL_checkstring(L, 1);
    bool clicked = false;
    if (auto* b = reqBackend(L)) clicked = b->smallButton(lbl);
    lua_pushboolean(L, clicked ? 1 : 0);
    return 1;
}

static int l_ui_checkbox(lua_State* L) {
    const char* lbl = luaL_checkstring(L, 1);
    bool v = lua_toboolean(L, 2) != 0;
    bool ch = false;
    if (auto* b = reqBackend(L)) ch = b->checkbox(lbl, &v);
    lua_pushboolean(L, v ? 1 : 0);
    lua_pushboolean(L, ch ? 1 : 0);
    return 2;
}

static int l_ui_sliderFloat(lua_State* L) {
    const char* lbl = luaL_checkstring(L, 1);
    float v = static_cast<float>(luaL_checknumber(L, 2));
    const float mn = static_cast<float>(luaL_checknumber(L, 3));
    const float mx = static_cast<float>(luaL_checknumber(L, 4));
    const char* fmt = luaL_optstring(L, 5, "%.3f");
    bool ch = false;
    if (auto* b = reqBackend(L)) ch = b->sliderFloat(lbl, &v, mn, mx, fmt);
    lua_pushnumber(L, v);
    lua_pushboolean(L, ch ? 1 : 0);
    return 2;
}

static int l_ui_sliderInt(lua_State* L) {
    const char* lbl = luaL_checkstring(L, 1);
    int v = static_cast<int>(luaL_checkinteger(L, 2));
    const int mn = static_cast<int>(luaL_checkinteger(L, 3));
    const int mx = static_cast<int>(luaL_checkinteger(L, 4));
    bool ch = false;
    if (auto* b = reqBackend(L)) ch = b->sliderInt(lbl, &v, mn, mx);
    lua_pushinteger(L, v);
    lua_pushboolean(L, ch ? 1 : 0);
    return 2;
}

static int l_ui_combo(lua_State* L) {
    const char* lbl = luaL_checkstring(L, 1);
    int idx = static_cast<int>(luaL_checkinteger(L, 2));
    luaL_checktype(L, 3, LUA_TTABLE);
    std::vector<std::string> items;
    const lua_Integer n = luaL_len(L, 3);
    for (lua_Integer i = 1; i <= n; ++i) {
        lua_rawgeti(L, 3, i);
        const char* s = lua_tostring(L, -1);
        items.emplace_back(s ? s : "");
        lua_pop(L, 1);
    }
    bool ch = false;
    if (auto* b = reqBackend(L)) ch = b->combo(lbl, &idx, items);
    lua_pushinteger(L, idx);
    lua_pushboolean(L, ch ? 1 : 0);
    return 2;
}

static int l_ui_beginMenu(lua_State* L) {
    const char* lbl = luaL_checkstring(L, 1);
    bool open = false;
    if (auto* b = reqBackend(L)) open = b->beginMenu(lbl);
    lua_pushboolean(L, open ? 1 : 0);
    return 1;
}

static int l_ui_endMenu(lua_State* L) {
    if (auto* b = reqBackend(L)) b->endMenu();
    return 0;
}

static int l_ui_menuItem(lua_State* L) {
    const char* lbl = luaL_checkstring(L, 1);
    const char* sc = luaL_optstring(L, 2, nullptr);
    const bool sel = lua_isnoneornil(L, 3) ? false : (lua_toboolean(L, 3) != 0);
    const bool en = lua_isnoneornil(L, 4) ? true : (lua_toboolean(L, 4) != 0);
    bool clicked = false;
    if (auto* b = reqBackend(L)) clicked = b->menuItem(lbl, sc, sel, en);
    lua_pushboolean(L, clicked ? 1 : 0);
    return 1;
}

static int l_ui_setTooltip(lua_State* L) {
    if (auto* b = reqBackend(L)) b->setTooltip(luaL_checkstring(L, 1));
    return 0;
}

static int l_ui_plotLines(lua_State* L) {
    const char* lbl = luaL_checkstring(L, 1);
    luaL_checktype(L, 2, LUA_TTABLE);
    const float height = static_cast<float>(luaL_optnumber(L, 3, 60.0));
    std::vector<float> vals;
    const lua_Integer n = std::min<lua_Integer>(luaL_len(L, 2), 4096);
    vals.reserve(static_cast<size_t>(n));
    for (lua_Integer i = 1; i <= n; ++i) {
        lua_rawgeti(L, 2, i);
        vals.push_back(static_cast<float>(lua_tonumber(L, -1)));
        lua_pop(L, 1);
    }
    if (auto* b = reqBackend(L)) {
        b->plotLines(lbl, vals.data(), static_cast<int>(vals.size()), height);
    }
    return 0;
}

static int l_ui_beginTable(lua_State* L) {
    const char* id = luaL_checkstring(L, 1);
    const int cols = static_cast<int>(luaL_checkinteger(L, 2));
    const bool border = lua_isnoneornil(L, 3) ? true : (lua_toboolean(L, 3) != 0);
    bool open = false;
    if (auto* b = reqBackend(L)) open = b->beginTable(id, cols, border);
    lua_pushboolean(L, open ? 1 : 0);
    return 1;
}

static int l_ui_tableSetupColumn(lua_State* L) {
    const char* lbl = luaL_checkstring(L, 1);
    const float w = static_cast<float>(luaL_optnumber(L, 2, 0.0));
    if (auto* b = reqBackend(L)) b->tableSetupColumn(lbl, w);
    return 0;
}

static int l_ui_tableHeadersRow(lua_State* L) {
    if (auto* b = reqBackend(L)) b->tableHeadersRow();
    return 0;
}

static int l_ui_tableNextRow(lua_State* L) {
    if (auto* b = reqBackend(L)) b->tableNextRow();
    return 0;
}

static int l_ui_tableNextColumn(lua_State* L) {
    bool vis = false;
    if (auto* b = reqBackend(L)) vis = b->tableNextColumn();
    lua_pushboolean(L, vis ? 1 : 0);
    return 1;
}

static int l_ui_endTable(lua_State* L) {
    if (auto* b = reqBackend(L)) b->endTable();
    return 0;
}

// One-liner bound directly to settingsRegistry with automatic [mn, mx] clamping
static int l_ui_settingSlider(lua_State* L) {
    auto* eng = getEngine(L);
    const char* key = luaL_checkstring(L, 1);
    const char* lbl = luaL_optstring(L, 2, key);
    if (!eng || !eng->bridge().findSetting || !eng->bridge().setSetting || !eng->backend()) {
        lua_pushboolean(L, 0);
        return 1;
    }
    SettingDesc sd;
    if (!eng->bridge().findSetting(key, sd)) {
        lua_pushboolean(L, 0);
        return 1;
    }
    const double mn = lua_isnoneornil(L, 3) ? sd.mn : std::max(sd.mn, static_cast<double>(lua_tonumber(L, 3)));
    const double mx = lua_isnoneornil(L, 4) ? sd.mx : std::min(sd.mx, static_cast<double>(lua_tonumber(L, 4)));
    bool changed = false;
    if (sd.kind == 1) {
        int iv = static_cast<int>(std::llround(sd.val));
        if (eng->backend()->sliderInt(lbl, &iv, static_cast<int>(mn), static_cast<int>(mx))) {
            eng->bridge().setSetting(key, static_cast<double>(iv), nullptr);
            changed = true;
        }
    } else {
        float fv = static_cast<float>(sd.val);
        const char* fmt = luaL_optstring(L, 5, "%.3f");
        if (eng->backend()->sliderFloat(lbl, &fv, static_cast<float>(mn), static_cast<float>(mx), fmt)) {
            eng->bridge().setSetting(key, static_cast<double>(fv), nullptr);
            changed = true;
        }
    }
    lua_pushboolean(L, changed ? 1 : 0);
    return 1;
}

static int l_ui_settingCheckbox(lua_State* L) {
    auto* eng = getEngine(L);
    const char* key = luaL_checkstring(L, 1);
    const char* lbl = luaL_optstring(L, 2, key);
    if (!eng || !eng->bridge().findSetting || !eng->bridge().setSetting || !eng->backend()) {
        lua_pushboolean(L, 0);
        return 1;
    }
    SettingDesc sd;
    if (!eng->bridge().findSetting(key, sd)) {
        lua_pushboolean(L, 0);
        return 1;
    }
    bool bv = (sd.val > 0.5);
    if (eng->backend()->checkbox(lbl, &bv)) {
        eng->bridge().setSetting(key, bv ? 1.0 : 0.0, nullptr);
        lua_pushboolean(L, 1);
        return 1;
    }
    lua_pushboolean(L, 0);
    return 1;
}

static const luaL_Reg kAerosLib[] = {
    {"get",    l_aeros_get},
    {"set",    l_aeros_set},
    {"keys",   l_aeros_keys},
    {"action", l_aeros_action},
    {"info",   l_aeros_info},
    {"probe",  l_aeros_probe},
    {"log",    l_aeros_log},
    {nullptr,  nullptr}
};

static const luaL_Reg kUiLib[] = {
    {"text",             l_ui_text},
    {"textDisabled",     l_ui_textDisabled},
    {"textColored",      l_ui_textColored},
    {"separator",        l_ui_separator},
    {"sameLine",         l_ui_sameLine},
    {"spacing",          l_ui_spacing},
    {"section",          l_ui_section},
    {"button",           l_ui_button},
    {"smallButton",      l_ui_smallButton},
    {"checkbox",         l_ui_checkbox},
    {"sliderFloat",      l_ui_sliderFloat},
    {"sliderInt",        l_ui_sliderInt},
    {"combo",            l_ui_combo},
    {"beginMenu",        l_ui_beginMenu},
    {"endMenu",          l_ui_endMenu},
    {"menuItem",         l_ui_menuItem},
    {"setTooltip",       l_ui_setTooltip},
    {"plotLines",        l_ui_plotLines},
    {"beginTable",       l_ui_beginTable},
    {"tableSetupColumn", l_ui_tableSetupColumn},
    {"tableHeadersRow",  l_ui_tableHeadersRow},
    {"tableNextRow",     l_ui_tableNextRow},
    {"tableNextColumn",  l_ui_tableNextColumn},
    {"endTable",         l_ui_endTable},
    {"settingSlider",    l_ui_settingSlider},
    {"settingCheckbox",  l_ui_settingCheckbox},
    {nullptr,            nullptr}
};

// ============================================================================
// LuaUIEngine implementation
// ============================================================================
LuaUIEngine::~LuaUIEngine() {
    shutdown();
}

void LuaUIEngine::shutdown() {
    if (L_) {
        lua_close(L_);
        L_ = nullptr;
    }
}

bool LuaUIEngine::initVM() {
    shutdown();
    L_ = luaL_newstate();
    if (!L_) {
        lastError_ = "Failed to allocate Lua 5.4 VM";
        return false;
    }

    // Sandboxed standard libraries (no os/io/package/debug shell access)
    luaL_requiref(L_, "_G", luaopen_base, 1); lua_pop(L_, 1);
    luaL_requiref(L_, LUA_MATHLIBNAME, luaopen_math, 1); lua_pop(L_, 1);
    luaL_requiref(L_, LUA_STRLIBNAME, luaopen_string, 1); lua_pop(L_, 1);
    luaL_requiref(L_, LUA_TABLIBNAME, luaopen_table, 1); lua_pop(L_, 1);
    luaL_requiref(L_, LUA_UTF8LIBNAME, luaopen_utf8, 1); lua_pop(L_, 1);

    // Strip dofile / loadfile from base so scripts stay self-contained
    lua_pushnil(L_); lua_setglobal(L_, "dofile");
    lua_pushnil(L_); lua_setglobal(L_, "loadfile");

    lua_pushlightuserdata(L_, this);
    lua_setfield(L_, LUA_REGISTRYINDEX, kRegEngineKey);

    luaL_newlib(L_, kAerosLib);
    lua_setglobal(L_, "aeros");

    luaL_newlib(L_, kUiLib);
    lua_setglobal(L_, "ui");

    return true;
}

bool LuaUIEngine::loadFile(const std::string& path) {
    scriptPath_ = path;
    lastFileMtimeNs_ = queryFileMtimeNs(path);
    std::ifstream f(path, std::ios::in);
    if (!f.is_open()) {
        lastError_ = "Cannot open Lua UI script: " + path;
        return false;
    }
    std::ostringstream ss;
    ss << f.rdbuf();
    return loadString(ss.str(), path);
}

bool LuaUIEngine::loadString(const std::string& code, const std::string& chunkName) {
    scriptCode_ = code;
    lastError_.clear();
    if (!initVM()) return false;

    const int loadErr = luaL_loadbuffer(L_, code.data(), code.size(), chunkName.c_str());
    if (loadErr != LUA_OK) {
        const char* msg = lua_tostring(L_, -1);
        lastError_ = msg ? msg : "Lua compile error";
        lua_pop(L_, 1);
        return false;
    }
    if (lua_pcall(L_, 0, 0, 0) != LUA_OK) {
        const char* msg = lua_tostring(L_, -1);
        lastError_ = msg ? msg : "Lua runtime error on init";
        lua_pop(L_, 1);
        return false;
    }
    ++reloadCount_;
    return true;
}

bool LuaUIEngine::reload() {
    if (!scriptPath_.empty()) return loadFile(scriptPath_);
    if (!scriptCode_.empty()) return loadString(scriptCode_, "user_menu.lua");
    return false;
}

bool LuaUIEngine::pollAutoReload(double nowSec, bool* outReloadOk) {
    if (!autoReload_ || scriptPath_.empty()) return false;
    if (lastPollTime_ >= 0.0 && (nowSec - lastPollTime_) < 0.5) return false;
    lastPollTime_ = nowSec;
    const long long mtime = queryFileMtimeNs(scriptPath_);
    if (mtime == 0 || mtime == lastFileMtimeNs_) return false;
    const bool ok = loadFile(scriptPath_);
    if (outReloadOk) *outReloadOk = ok;
    return true;
}

bool LuaUIEngine::callGlobalVoidFn(const char* fnName) {
    if (!L_ || !lastError_.empty()) return false;
    lua_getglobal(L_, fnName);
    if (!lua_isfunction(L_, -1)) {
        lua_pop(L_, 1);
        return true; // optional hook not defined
    }
    if (lua_pcall(L_, 0, 0, 0) != LUA_OK) {
        const char* msg = lua_tostring(L_, -1);
        lastError_ = msg ? msg : "Lua runtime error";
        lua_pop(L_, 1);
        return false;
    }
    return true;
}

bool LuaUIEngine::callDrawMenu() {
    return callGlobalVoidFn("on_draw_menu");
}

bool LuaUIEngine::callDrawPanel() {
    return callGlobalVoidFn("on_draw_panel");
}

} // namespace aerosui
