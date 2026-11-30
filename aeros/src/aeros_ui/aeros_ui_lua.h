#pragma once
// ============================================================================
// AerosLuaUI — embedded Lua 5.4.7 sandboxed UI & user-menu scripting engine.
// Zero Dear ImGui dependency in core. Can drive either standalone aerosui::Context
// or an external UIBackend adapter (used during gradual migration).
// ============================================================================

#include "aeros_ui.h"

#include <functional>
#include <string>
#include <vector>

struct lua_State;

namespace aerosui {

struct SettingDesc {
    std::string key;
    int kind = 2; // 0=bool, 1=int, 2=float
    double val = 0.0;
    double mn = 0.0;
    double mx = 1.0;
    double def = 0.0;
};

struct EngineInfoSnapshot {
    std::string version;
    bool lbmEnabled = false;
    bool lbmInitialized = false;
    int lbmStep = 0;
    float lbmCd = 0.0f;
    float lbmCl = 0.0f;
    float fps = 0.0f;
    bool modelLoaded = false;
    int vertexCount = 0;
};

struct ProbeSample {
    float vx = 0.0f, vy = 0.0f, vz = 0.0f;
    float speed = 0.0f;
    float pressurePa = 0.0f;
    float cp = 0.0f;
    float vorticity = 0.0f;
    float mach = 0.0f;
    bool solid = false;
};

// Engine bridge callbacks (decoupled from globals/ImGui/OpenGL)
struct LuaEngineBridge {
    std::function<bool(const std::string& key, SettingDesc& out)> findSetting;
    std::function<bool(const std::string& key, double value, double* clampedOut)> setSetting;
    std::function<void(std::vector<SettingDesc>& out)> listSettings;
    std::function<void(const std::string& action)> runAction;
    std::function<EngineInfoSnapshot()> getInfo;
    std::function<ProbeSample(float x, float y, float z)> probePoint;
    std::function<void(const std::string& msg)> logInfo;
};

// Abstract UI backend driven by Lua ui.* calls.
// Default implementation delegates to aerosui::Context; the app can also
// attach an adapter during phased migration.
struct LuaUIBackend {
    virtual ~LuaUIBackend() = default;
    virtual void text(const char* s) = 0;
    virtual void textDisabled(const char* s) = 0;
    virtual void textColored(float r, float g, float b, float a, const char* s) = 0;
    virtual void separator() = 0;
    virtual void sameLine() = 0;
    virtual void spacing() = 0;
    virtual bool section(const char* label, bool defaultOpen) = 0;
    virtual bool button(const char* label) = 0;
    virtual bool smallButton(const char* label) = 0;
    virtual bool checkbox(const char* label, bool* v) = 0;
    virtual bool sliderFloat(const char* label, float* v, float mn, float mx, const char* fmt) = 0;
    virtual bool sliderInt(const char* label, int* v, int mn, int mx) = 0;
    virtual bool combo(const char* label, int* idx, const std::vector<std::string>& items) = 0;
    virtual bool beginMenu(const char* label) = 0;
    virtual void endMenu() = 0;
    virtual bool menuItem(const char* label, const char* shortcut, bool selected, bool enabled) = 0;
    virtual void setTooltip(const char* s) = 0;
    virtual void plotLines(const char* label, const float* values, int count, float height) = 0;
    virtual bool beginTable(const char* id, int columns, bool border) = 0;
    virtual void tableSetupColumn(const char* label, float width) = 0;
    virtual void tableHeadersRow() = 0;
    virtual void tableNextRow() = 0;
    virtual bool tableNextColumn() = 0;
    virtual void endTable() = 0;
};

class StandaloneLuaUIBackend : public LuaUIBackend {
public:
    explicit StandaloneLuaUIBackend(Context& ctx) : ctx_(ctx) {}
    void text(const char* s) override { ctx_.textUnformatted(s); }
    void textDisabled(const char* s) override { ctx_.textDisabled("%s", s); }
    void textColored(float r, float g, float b, float a, const char* s) override {
        ctx_.textColored(rgbaF(r, g, b, a), "%s", s);
    }
    void separator() override { ctx_.separator(); }
    void sameLine() override { ctx_.sameLine(); }
    void spacing() override { ctx_.spacing(); }
    bool section(const char* label, bool defaultOpen) override {
        return ctx_.collapsingHeader(label, defaultOpen);
    }
    bool button(const char* label) override { return ctx_.button(label); }
    bool smallButton(const char* label) override { return ctx_.smallButton(label); }
    bool checkbox(const char* label, bool* v) override { return ctx_.checkbox(label, v); }
    bool sliderFloat(const char* label, float* v, float mn, float mx, const char* fmt) override {
        return ctx_.sliderFloat(label, v, mn, mx, fmt);
    }
    bool sliderInt(const char* label, int* v, int mn, int mx) override {
        return ctx_.sliderInt(label, v, mn, mx);
    }
    bool combo(const char* label, int* idx, const std::vector<std::string>& items) override {
        std::vector<const char*> ptrs;
        ptrs.reserve(items.size());
        for (const auto& it : items) ptrs.push_back(it.c_str());
        return ctx_.combo(label, idx, ptrs.data(), static_cast<int>(ptrs.size()));
    }
    bool beginMenu(const char* label) override { return ctx_.beginMenu(label); }
    void endMenu() override { ctx_.endMenu(); }
    bool menuItem(const char* label, const char* shortcut, bool selected, bool enabled) override {
        return ctx_.menuItem(label, shortcut, selected, enabled);
    }
    void setTooltip(const char* s) override { ctx_.setTooltip("%s", s); }
    void plotLines(const char* label, const float* values, int count, float height) override {
        ctx_.plotLines(label, values, count, 0.0f, 0.0f, height);
    }
    bool beginTable(const char* id, int columns, bool border) override {
        return ctx_.beginTable(id, columns, border);
    }
    void tableSetupColumn(const char* label, float width) override {
        ctx_.tableSetupColumn(label, width);
    }
    void tableHeadersRow() override { ctx_.tableHeadersRow(); }
    void tableNextRow() override { ctx_.tableNextRow(); }
    bool tableNextColumn() override { return ctx_.tableNextColumn(); }
    void endTable() override { ctx_.endTable(); }

private:
    Context& ctx_;
};

class LuaUIEngine {
public:
    LuaUIEngine() = default;
    ~LuaUIEngine();

    LuaUIEngine(const LuaUIEngine&) = delete;
    LuaUIEngine& operator=(const LuaUIEngine&) = delete;

    void setBridge(LuaEngineBridge bridge) { bridge_ = std::move(bridge); }
    void setBackend(LuaUIBackend* backend) { backend_ = backend; }

    // Load script from file or in-memory string (sandboxed Lua 5.4.7 VM).
    bool loadFile(const std::string& path);
    bool loadString(const std::string& code, const std::string& chunkName = "user_menu.lua");
    bool reload();
    void shutdown();

    // Check file mtime periodically and auto-reload on disk edits (every ~0.5 s).
    // Returns true if a reload occurred.
    bool pollAutoReload(double nowSec, bool* outReloadOk = nullptr);
    void setAutoReloadEnabled(bool enabled) { autoReload_ = enabled; }
    bool autoReloadEnabled() const { return autoReload_; }

    // Invoke optional global Lua callbacks safely via lua_pcall:
    //   on_draw_menu()   — inside top menu bar ("Scripts (Lua)" or custom menus)
    //   on_draw_panel()  — inside user Lua panel / Properties section
    bool callDrawMenu();
    bool callDrawPanel();

    bool isLoaded() const { return L_ != nullptr && !scriptCode_.empty(); }
    bool hasError() const { return !lastError_.empty(); }
    const std::string& lastError() const { return lastError_; }
    const std::string& scriptPath() const { return scriptPath_; }
    int reloadCount() const { return reloadCount_; }

    // Exposed internals for static C-to-Lua trampolines
    LuaEngineBridge& bridge() { return bridge_; }
    LuaUIBackend* backend() { return backend_; }

private:
    lua_State* L_ = nullptr;
    LuaEngineBridge bridge_{};
    LuaUIBackend* backend_ = nullptr;
    std::string scriptPath_;
    std::string scriptCode_;
    std::string lastError_;
    int reloadCount_ = 0;
    bool autoReload_ = true;
    double lastPollTime_ = -1.0;
    long long lastFileMtimeNs_ = 0;

    bool initVM();
    bool callGlobalVoidFn(const char* fnName);
};

} // namespace aerosui
