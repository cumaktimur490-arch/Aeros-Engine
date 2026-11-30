-- ============================================================================
-- Aeros Engine — User-Editable UI & Presets Script (Lua 5.4)
-- Edit and save this file while Aeros Engine is running: Auto-reload applies
-- changes within ~0.5 s (or press Ctrl+F9 / Scripts -> Reload Lua UI).
--
-- Physics safety:
--   * aeros.set(key, val) clamps every value to its validated [min, max] range.
--   * Syntax/runtime errors are isolated here and never crash the C++ solver.
-- ============================================================================

local PRESETS = {
    { name = "City Cruise (50 km/h)",        speed = 13.89,  elev = 0.0, azim = 0.0,  sliceRes = 128 },
    { name = "Highway (130 km/h)",           speed = 36.11,  elev = 0.0, azim = 0.0,  sliceRes = 128 },
    { name = "Crosswind (120 km/h, 15 deg)", speed = 33.33,  elev = 0.0, azim = 15.0, sliceRes = 144 },
    { name = "Sport Track (250 km/h)",       speed = 69.44,  elev = 0.0, azim = 0.0,  sliceRes = 160 },
    { name = "Hypercar Max (500 km/h)",      speed = 138.89, elev = 0.0, azim = 0.0,  sliceRes = 192 },
}

local probe_x, probe_y, probe_z = 0.0, 0.2, 0.0
local probe_hist = {}

local function apply_preset(p)
    aeros.set("flowSpeed", p.speed)
    aeros.set("flowElevation", p.elev)
    aeros.set("flowAzimuth", p.azim)
    aeros.set("aeroSliceResolution", p.sliceRes)
    aeros.action("streamlines_rebuild")
    aeros.log("Applied Lua preset: " .. p.name)
end

-- Called inside the top menu bar ("Scripts (Lua)" menu)
function on_draw_menu()
    if ui.beginMenu("Quick Presets") then
        for _, p in ipairs(PRESETS) do
            if ui.menuItem(p.name) then
                apply_preset(p)
            end
        end
        ui.endMenu()
    end

    if ui.beginMenu("Solver Actions") then
        local info = aeros.info()
        local lbmLbl = info.lbm_enabled and "Disable LBM Solver" or "Enable LBM Solver (Instant)"
        if ui.menuItem(lbmLbl) then
            aeros.action("lbm_toggle")
        end
        if ui.menuItem("Step LBM Once") then
            aeros.action("lbm_step")
        end
        if ui.menuItem("Reset LBM Field") then
            aeros.action("lbm_reset")
        end
        ui.separator()
        if ui.menuItem("Rebuild Streamlines") then
            aeros.action("streamlines_rebuild")
        end
        if ui.menuItem("Reset All Settings") then
            aeros.action("reset_settings")
        end
        ui.endMenu()
    end

    if ui.beginMenu("Theme") then
        if ui.menuItem("Engineering Dark") then aeros.action("theme_dark") end
        if ui.menuItem("ParaView Light") then aeros.action("theme_light") end
        ui.endMenu()
    end

    ui.separator()
    if ui.menuItem("Open Lua Script Panel") then
        aeros.action("open_lua_panel")
    end
    if ui.menuItem("Reload Lua UI", "Ctrl+F9") then
        aeros.action("reload_lua")
    end
end

-- Called inside the "User Menu (Lua)" Properties section
function on_draw_panel()
    local info = aeros.info()
    ui.text(string.format("Aeros %s  |  %.0f FPS  |  LBM %s (step %d)",
        info.version or "?", info.fps or 0,
        info.lbm_enabled and "ON" or "OFF", info.lbm_step or 0))
    if info.lbm_enabled then
        ui.textColored(0.25, 0.78, 0.55, 1.0,
            string.format("Cd = %.4f   Cl = %.4f", info.lbm_cd or 0.0, info.lbm_cl or 0.0))
    end
    ui.separator()

    if ui.section("Speed & Tunnel Presets", true) then
        for i, p in ipairs(PRESETS) do
            if ui.button(p.name) then
                apply_preset(p)
            end
            if i % 2 == 1 and i < #PRESETS then
                ui.sameLine()
            end
        end
    end

    ui.spacing()
    if ui.section("Live Flow & Visualization Controls", true) then
        local ch = ui.settingSlider("flowSpeed", "Flow Speed (m/s)", 0.0, 150.0, "%.2f")
        if ch then aeros.action("streamlines_rebuild") end
        ui.settingSlider("flowAzimuth", "Crosswind Azimuth (deg)", -45.0, 45.0, "%.1f")
        ui.settingSlider("flowElevation", "Flow Elevation (deg)", -30.0, 30.0, "%.1f")
        ui.settingSlider("aeroSliceResolution", "CFD Slice Resolution", 32, 192)
        ui.settingCheckbox("aeroShowSlice", "Show CFD Slice")
        ui.sameLine()
        ui.settingCheckbox("showStreamlines", "Show Streamlines")
    end

    ui.spacing()
    if ui.section("Point Probe (aeros.probe)", false) then
        probe_x = ui.sliderFloat("Probe X (m)", probe_x, -5.0, 5.0, "%.2f")
        probe_y = ui.sliderFloat("Probe Y (m)", probe_y, -5.0, 5.0, "%.2f")
        probe_z = ui.sliderFloat("Probe Z (m)", probe_z, -5.0, 5.0, "%.2f")
        local s = aeros.probe(probe_x, probe_y, probe_z)
        table.insert(probe_hist, s.speed or 0.0)
        if #probe_hist > 48 then table.remove(probe_hist, 1) end

        if ui.beginTable("##luaProbeTbl", 2, true) then
            ui.tableSetupColumn("Metric", 130)
            ui.tableSetupColumn("Value", 130)
            ui.tableHeadersRow()
            ui.tableNextRow()
            ui.tableNextColumn(); ui.text("|V| (m/s)")
            ui.tableNextColumn(); ui.text(string.format("%.2f (M %.3f)", s.speed or 0, s.mach or 0))
            ui.tableNextRow()
            ui.tableNextColumn(); ui.text("p / Cp")
            ui.tableNextColumn(); ui.text(string.format("%.1f Pa / %.3f", s.p or 0, s.cp or 0))
            ui.tableNextRow()
            ui.tableNextColumn(); ui.text("Vorticity")
            ui.tableNextColumn(); ui.text(string.format("%.2f 1/s", s.vort or 0))
            ui.endTable()
        end
        ui.plotLines("|V| history", probe_hist, 48)
    end

    ui.spacing()
    if ui.section("Solver & Script Tools", false) then
        if ui.button(info.lbm_enabled and "Disable LBM" or "Enable LBM (Instant)") then
            aeros.action("lbm_toggle")
        end
        ui.sameLine()
        if ui.button("Rebuild Flow") then
            aeros.action("streamlines_rebuild")
        end
        ui.sameLine()
        if ui.button("Reload Script") then
            aeros.action("reload_lua")
        end
    end
end
