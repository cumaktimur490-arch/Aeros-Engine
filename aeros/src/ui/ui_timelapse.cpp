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
#include "aero_ui_theme.h"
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

float tlValFps(const TLFrame& f)      { return f.fps; }
float tlValFrameMs(const TLFrame& f)  { return f.frameMs; }
float tlValLbmMs(const TLFrame& f)    { return f.lbmMs; }
float tlValLiftY(const TLFrame& f)    { return f.lift[1]; }
float tlValDragLen(const TLFrame& f)  { return std::sqrt(f.drag[0]*f.drag[0] + f.drag[1]*f.drag[1] + f.drag[2]*f.drag[2]); }
float tlValTke(const TLFrame& f)      { return f.lbmTke; }
float tlValResidual(const TLFrame& f) { return f.residualRho; }
float tlValVmax(const TLFrame& f)     { return f.lbmVmax; }
float tlValDrawn(const TLFrame& f)    { return (float)f.drawn; }
float tlValNonFinite(const TLFrame& f){ return (float)f.nonfinite; }
// v1.27.0 — суммарные аномалии решателя LBM: отрицательные популяции и значения,
// которые пришлось заменить как нефизические. Нуль — расчёт чистый.
float tlValLbmAnomaly(const TLFrame& f) { return (float)(f.negPops + f.badPops); }
// v1.29.0 — фактическая частота тактов физики. По этому графику видно, держится ли
// заданный режим и в каком месте расчёт начал отставать от реального времени.
float tlValPhysHz(const TLFrame& f)   { return f.physAchievedHz; }

// =====================================================

// График истории: окно из tlChartFrames кадров, заканчивающееся на курсоре.
void drawTLChart(const char* label, float (*get)(const TLFrame&), ImU32 color, float height) {
    int count = timelapseFrameCount();
    if (count < 2) { ImGui::Text("%s: %s", label, _TR("no data", "нет данных")); return; }

    int shown = tlChartFrames;
    if (shown <= 0 || shown > count) shown = count;
    int base = timelapsePlayIndex();
    if (base < 0) base = count - 1;
    int startIdx = base - shown + 1;
    if (startIdx < 0) startIdx = 0;
    int n = base - startIdx + 1;

    TLFrame f;
    float lo = 1e30f, hi = -1e30f;
    for (int i = startIdx; i <= base; ++i) {
        if (!timelapseGetFrame(i, &f)) continue;
        float v = get(f);
        if (!std::isfinite(v)) continue;
        if (v < lo) lo = v;
        if (v > hi) hi = v;
    }
    if (lo > hi) { lo = 0.0f; hi = 1.0f; }
    if (hi - lo < 1e-9f) { lo -= 0.5f; hi += 0.5f; }

    const aeroui::ThemePalette& pal = aeroui::themePalette(uiTheme);
    ImVec2 p = ImGui::GetCursorScreenPos();
    float w = ImGui::GetContentRegionAvail().x;
    if (w < 60.0f) w = 240.0f;
    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->AddRectFilled(p, ImVec2(p.x + w, p.y + height), ImGui::GetColorU32(pal.bgInput), 2.0f);
    // нулевой уровень, если он попадает в диапазон
    if (lo < 0.0f && hi > 0.0f) {
        float zy = p.y + height - height * (0.0f - lo) / (hi - lo);
        dl->AddLine(ImVec2(p.x, zy), ImVec2(p.x + w, zy), ImGui::GetColorU32(pal.borderStrong), 1.0f);
    }
    dl->AddRect(p, ImVec2(p.x + w, p.y + height), ImGui::GetColorU32(pal.border), 2.0f);

    ImVec2 prev(0.0f, 0.0f);
    bool hasPrev = false;
    for (int k = 0; k < n; ++k) {
        if (!timelapseGetFrame(startIdx + k, &f)) { hasPrev = false; continue; }
        float v = get(f);
        if (!std::isfinite(v)) { hasPrev = false; continue; }
        float x = p.x + w * (n > 1 ? (float)k / (float)(n - 1) : 1.0f);
        float t = (v - lo) / (hi - lo);
        t = t < 0.0f ? 0.0f : (t > 1.0f ? 1.0f : t);
        ImVec2 cur(x, p.y + height - height * t);
        if (hasPrev) dl->AddLine(prev, cur, color, 1.4f);
        prev = cur; hasPrev = true;
    }
    // курсор воспроизведения — правый край показанного окна
    if (n > 0) {
        float x = p.x + w - 1.0f;
        dl->AddLine(ImVec2(x, p.y), ImVec2(x, p.y + height), ImGui::GetColorU32(pal.accent), 1.6f);
    }
    ImGui::Dummy(ImVec2(w, height));
    ImGui::Text("%s: %.4g … %.4g  (%s %.4g)", label, lo, hi, _TR("now", "сейчас"),
                timelapseGetFrame(base, &f) ? get(f) : 0.0f);
}

// Тепловой срез записанного поля давления. axis: 0 = XY, 1 = XZ, 2 = YZ.
void drawTLFieldSlice(const std::vector<unsigned char>& field, float lo, float hi,
                      int axis, const char* title, float cell) {
    const int R = timelapseFieldRes();
    int mid = R / 2;
    ImGui::TextUnformatted(title);
    ImVec2 p = ImGui::GetCursorScreenPos();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    for (int b = 0; b < R; ++b) {
        for (int a = 0; a < R; ++a) {
            int ix, iy, iz;
            if (axis == 0)      { ix = a; iy = b; iz = mid; }
            else if (axis == 1) { ix = a; iy = mid; iz = b; }
            else                { ix = mid; iy = b; iz = a; }
            unsigned char v = timelapseFieldAt(field, ix, iy, iz);
            ImU32 col;
            if (v == TL_FIELD_NODATA) {
                col = ImGui::GetColorU32(aeroui::themePalette(uiTheme).bgCanvas);        // нет данных: твёрдое тело / вне области
            } else {
                float t = (float)v / 250.0f;
                float cp = lo + (hi - lo) * t;
                glm::vec3 c = pressureColorInRange(cp, lo, hi);
                col = IM_COL32((int)(c.x * 255.0f), (int)(c.y * 255.0f), (int)(c.z * 255.0f), 255);
            }
            // вертикальная ось экрана направлена вниз, поэтому b инвертируем
            float y0 = p.y + cell * (float)(R - 1 - b);
            dl->AddRectFilled(ImVec2(p.x + cell * (float)a, y0),
                              ImVec2(p.x + cell * (float)(a + 1) + 0.6f, y0 + cell + 0.6f), col);
        }
    }
    ImGui::Dummy(ImVec2(cell * (float)R, cell * (float)R));
}


void drawTimelapsePanel() {
    if (!ImGui::CollapsingHeader(_TR("Physics Recorder & Timelapse",
                                     "Самописец и таймлапс физики"),
                                 ImGuiTreeNodeFlags_DefaultOpen))
        return;

    ImGui::Text("%s", _TR("F7 — record, F8 — play/pause. History lets you rewind the simulation.",
                          "F7 — запись, F8 — воспроизведение. Историю расчёта можно отмотать назад."));

    if (ImGui::Checkbox(_TR("Record timelapse (F7)", "Запись таймлапса (F7)"), &tlEnabled)) {
        if (tlEnabled) { tlPlaying = false; timelapseClear(); tlShowWindow = true; }
        debugLogAction("таймлапс", "запись %s (панель)", tlEnabled ? "ВКЛЮЧЕНА" : "выключена");
    }
    ImGui::SameLine();
    if (ImGui::Button(_TR("Clear", "Очистить"))) timelapseClear();
    ImGui::SameLine();
    if (ImGui::Button(_TR("Export CSV", "Экспорт CSV"))) {
        g_lastTimelapsePath = timelapseExportCSV();
        if (g_lastTimelapsePath.empty())
            DBG_ERROR("таймлапс: экспорт CSV не удался");
    }

    if (ImGui::Checkbox(_TR("Background history (always keep the ring buffer)",
                            "Фоновая история (держать кольцо постоянно)"), &tlAutoRecord))
        debugLogAction("таймлапс", "фоновая история %s", tlAutoRecord ? "включена" : "выключена");
    ImGui::SameLine();
    ImGui::TextDisabled("%s", _TR("so the history exists at the moment of a failure",
                                  "чтобы история была к моменту сбоя"));

    int cap = tlCapacity;
    if (ImGui::SliderInt(_TR("Buffer capacity, frames", "Ёмкость буфера, кадров"), &cap, 300, 60000)) {
        tlCapacity = cap;      // буфер пересоздаётся при следующей записи (история очищается)
    }
    int fe = tlFieldEvery;
    if (ImGui::SliderInt(_TR("Field snapshot every N frames", "Снимок поля каждый N-й кадр"), &fe, 0, 120)) {
        tlFieldEvery = fe;
        debugLogAction("таймлапс", "снимок поля каждый %d-й кадр", fe);
    }
    int cf = tlChartFrames;
    if (ImGui::SliderInt(_TR("Chart window, frames", "Окно графиков, кадров"), &cf, 60, 6000))
        tlChartFrames = cf;

    int count = timelapseFrameCount();
    ImGui::Text("%s: %d / %lld  |  %s: %lld  |  %s: %d",
                _TR("Frames in buffer", "Кадров в буфере"), count, timelapseFramesRecorded(),
                _TR("overwritten", "перезаписано"), timelapseTotalDropped(),
                _TR("field snapshots", "снимков поля"), timelapseFieldCount());
    float recFps = timelapseRecordedFps();
    ImGui::Text("%s: %.1f s  |  %s: %.1f  |  %s: %.1f МБ",
                _TR("Duration", "Длительность"), timelapseDurationSeconds(),
                _TR("recording FPS", "частота записи"), recFps,
                _TR("memory", "память"),
                (float)(count * (int)sizeof(TLFrame) + timelapseFieldCount() * timelapseFieldRes()
                        * timelapseFieldRes() * timelapseFieldRes()) / 1048576.0f);

    ImGui::Separator();
    ImGui::Text("%s", _TR("Playback", "Воспроизведение"));
    if (ImGui::Button(tlPlaying ? _TR("Pause (F8)", "Пауза (F8)") : _TR("Play (F8)", "Воспроизвести (F8)"))) {
        if (count <= 0) {
            ImGui::OpenPopup(_TR("Timelapse is empty", "Таймлапс пуст"));
        } else {
            tlPlaying = !tlPlaying;
            tlShowWindow = true;
            if (tlPlaying && timelapsePlayIndex() >= count - 1) timelapsePlayFromStart();
            debugLogAction("таймлапс", "воспроизведение %s (панель)", tlPlaying ? "СТАРТ" : "ПАУЗА");
        }
    }
    if (ImGui::BeginPopupModal(_TR("Timelapse is empty", "Таймлапс пуст"), nullptr,
                               ImGuiWindowFlags_AlwaysAutoResize)) {
        ImGui::Text("%s", _TR("Nothing recorded yet. Press F7 or enable background history.",
                              "Записи ещё нет. Нажмите F7 или включите фоновую историю."));
        if (ImGui::Button("OK") || ImGui::IsKeyPressed(ImGuiKey_Escape, false)) ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
    }
    ImGui::SameLine();
    if (ImGui::Button("|<")) timelapsePlayFromStart();
    ImGui::SameLine();
    if (ImGui::Button(">|")) timelapsePlayFromEnd();
    ImGui::SameLine();
    ImGui::Checkbox(_TR("Loop", "По кругу"), &tlLoop);

    if (ImGui::SliderFloat(_TR("Speed (1 = real time)", "Скорость (1 = реальное время)"), &tlSpeed, 0.1f, 32.0f, "%.2fx"))
        debugLogAction("таймлапс", "скорость воспроизведения %.2fx", tlSpeed);

    int idx = timelapsePlayIndex();
    if (count > 0) {
        if (ImGui::SliderInt(_TR("Frame in buffer", "Кадр в буфере"), &idx, 0, count - 1))
            timelapseSetPlayIndex(idx);
    }

    ImGui::Checkbox(_TR("Show timelapse window", "Показывать окно таймлапса"), &tlShowWindow);
    ImGui::SameLine();
    ImGui::Checkbox(_TR("Show pressure field", "Показывать поле давления"), &tlShowField);

    if (!g_lastTimelapsePath.empty())
        ImGui::TextWrapped("%s: %s", _TR("History saved to", "История сохранена"), g_lastTimelapsePath.c_str());
    ImGui::TextWrapped("%s", _TR("The history is attached to the debug report (F10) and exported to logs/timelapse-*.csv on exit.",
                                 "Сводка истории входит в отладочный отчёт (F10), а при выходе она выгружается в logs/timelapse-*.csv."));
}

void drawTimelapseWindow() {
    if (!tlShowWindow) return;

    const float W = (float)(display_w > 200 ? display_w : 800);
    const float H = (float)(display_h > 200 ? display_h : 600);
    const char* title = tlFullscreen
        ? _TR("Physics recorder - fullscreen (F11 to exit)", "Самописец физики - на всё окно (F11 - выйти)")
        : _TR("Physics timelapse (F7 record / F8 play / F11 fullscreen)",
              "Таймлапс физики (F7 запись / F8 просмотр / F11 на всё окно)");

    ImGuiWindowFlags flags = ImGuiWindowFlags_NoCollapse;
    if (tlFullscreen) {
        // Режим «на всё окно»: панель занимает весь экран, графики и поле давления
        // растягиваются по доступной площади, а не сидят в фиксированном размере 760x520.
        ImGui::SetNextWindowPos(ImVec2(0.0f, 0.0f));
        ImGui::SetNextWindowSize(ImVec2(W, H));
        flags |= ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings;
    } else {
        // v1.28.0 — в пристыкованной компоновке окно самописца встаёт в свободный
        // центр между навигатором и панелью свойств, а не поверх них.
        float sideL = uiShowTree  ? (float)uiTreeW  + 8.0f : 12.0f;
        float sideR = uiShowProps ? (float)uiPropsW + 8.0f : 12.0f;
        float botH  = uiShowConsole ? (float)uiBottomH + 8.0f : 12.0f;
        float freeW = W - sideL - sideR;
        float freeH = H - botH - 12.0f;
        if (freeW < 320.0f) { sideL = 12.0f; freeW = W - 24.0f; }
        if (freeH < 240.0f) freeH = 240.0f;
        ImGui::SetNextWindowPos(ImVec2(sideL, 8.0f), ImGuiCond_FirstUseEver);
        ImGui::SetNextWindowSize(ImVec2(freeW, freeH), ImGuiCond_FirstUseEver);
    }

    if (!ImGui::Begin(title, &tlShowWindow, flags)) { ImGui::End(); return; }
    if (uiScale > 0.5f) ImGui::SetWindowFontScale(glm::clamp(uiScale, 0.7f, 2.0f));

    int count = timelapseFrameCount();
    TLFrame f;
    if (count <= 0 || !timelapseGetPlayFrame(&f)) {
        ImGui::TextWrapped("%s", _TR("Nothing recorded yet. Press F7 (or enable background history) and let the simulation run.",
                                     "Записи ещё нет. Нажмите F7 (или включите фоновую историю) и дайте расчёту поработать."));
        ImGui::Separator();
        if (ImGui::Button(_TR("Exit fullscreen (F11)", "Выйти из полноэкранного режима (F11)"))) tlFullscreen = false;
        ImGui::End();
        return;
    }

    // ---------- Панель инструментов: всё в одну-две строки ----------
    if (ImGui::Button(tlEnabled ? _TR("Stop rec (F7)", "Стоп записи (F7)") : _TR("Record (F7)", "Запись (F7)"))) {
        tlEnabled = !tlEnabled;
        if (tlEnabled) { tlPlaying = false; timelapseClear(); }
        debugLogAction("таймлапс", "запись %s (окно самописца)", tlEnabled ? "ВКЛЮЧЕНА" : "выключена");
    }
    ImGui::SameLine();
    if (ImGui::Button(tlPlaying ? _TR("Pause (F8)", "Пауза (F8)") : _TR("Play (F8)", "Просмотр (F8)"))) {
        tlPlaying = !tlPlaying;
        if (tlPlaying && timelapsePlayIndex() >= count - 1) timelapsePlayFromStart();
        debugLogAction("таймлапс", "воспроизведение %s (окно самописца)", tlPlaying ? "СТАРТ" : "ПАУЗА");
    }
    ImGui::SameLine(); if (ImGui::Button("|<")) timelapsePlayFromStart();
    ImGui::SameLine(); if (ImGui::Button(">|")) timelapsePlayFromEnd();
    ImGui::SameLine(); ImGui::Checkbox(_TR("Loop", "По кругу"), &tlLoop);
    ImGui::SameLine();
    ImGui::SetNextItemWidth(110.0f);
    ImGui::SliderFloat("##tlspeed", &tlSpeed, 0.1f, 32.0f, "%.1fx");
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", _TR("Playback speed, 1x = real recording time",
                                                             "Скорость просмотра, 1x = реальное время записи"));
    ImGui::SameLine();
    if (ImGui::Button(tlFullscreen ? _TR("Windowed", "В окно") : _TR("Fullscreen (F11)", "На всё окно (F11)"))) {
        tlFullscreen = !tlFullscreen;
        debugLogAction("таймлапс", "полноэкранный режим %s", tlFullscreen ? "включён" : "выключен");
    }
    ImGui::SameLine();
    if (ImGui::Button(_TR("Export CSV", "Экспорт CSV"))) {
        g_lastTimelapsePath = timelapseExportCSV();
        debugLogAction("таймлапс", "экспорт истории из окна самописца: %s",
                       g_lastTimelapsePath.empty() ? "ОШИБКА" : g_lastTimelapsePath.c_str());
    }
    ImGui::SameLine();
    if (ImGui::Button(_TR("Report (F10)", "Отчёт (F10)"))) {
        g_lastDebugReportPath = debugLogSaveReport();
        debugLogAction("кнопка", "отладочный отчёт из окна самописца");
    }
    ImGui::SameLine();
    ImGui::Checkbox(_TR("Field", "Поле"), &tlShowField);

    // ---------- Ползунок по всей ширине ----------
    int idx = timelapsePlayIndex();
    ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x);
    if (ImGui::SliderInt("##tlscrub", &idx, 0, count - 1, _TR("frame %d", "кадр %d")))
        timelapseSetPlayIndex(idx);

    long long frameNo = f.frame;
    ImGui::Text("%s %lld  |  %s %.2f s  |  %s  |  %s: %d / %lld  |  %s: %.1f s  |  %s %.1f",
                _TR("sim frame", "кадр симуляции"), frameNo,
                _TR("record time", "время записи"), f.time_s,
                f.backendCuda ? "CUDA" : "CPU",
                _TR("in buffer", "в буфере"), count, timelapseFramesRecorded(),
                _TR("duration", "длительность"), timelapseDurationSeconds(),
                _TR("rec FPS", "частота записи"), timelapseRecordedFps());

    ImGui::Separator();

    // ---------- Рабочая площадь: графики слева, поле давления справа ----------
    const int   nCharts = 12;   // v1.29.0 — добавлен график такта физики
    const float readoutH = tlFullscreen ? 120.0f : 96.0f;
    float body = ImGui::GetContentRegionAvail().y - readoutH;
    if (body < 120.0f) body = 120.0f;
    float totalW = ImGui::GetContentRegionAvail().x;
    float chartsW = tlShowField ? totalW * 0.58f : totalW;
    if (chartsW < 220.0f) chartsW = totalW;

    // Высота одного графика — по доступной площади, а не фиксированная.
    // На каждый график уходит chartH плюс строка подписи (~18 px), поэтому
    // вычитаем её, иначе в низком окне последние графики обрезались.
    float chartH = body / (float)nCharts - 18.0f;
    if (chartH < 18.0f) chartH = 18.0f;
    if (chartH > 150.0f) chartH = 150.0f;

    // Прокрутку оставляем: если окно всё же ниже суммы графиков, пользователь
    // сможет долистать, а не увидит обрезанный низ.
    const aeroui::ThemePalette& palTL = aeroui::themePalette(uiTheme);
    const ImU32 cAccent = ImGui::GetColorU32(palTL.accent);
    const ImU32 cMuted  = ImGui::GetColorU32(palTL.textMuted);
    const ImU32 cOk     = ImGui::GetColorU32(palTL.okCol);
    const ImU32 cWarn   = ImGui::GetColorU32(palTL.warnCol);
    const ImU32 cErr    = ImGui::GetColorU32(palTL.errCol);
    ImGui::BeginChild("##tlCharts", ImVec2(chartsW, body));
    drawTLChart(_TR("FPS", "FPS"), tlValFps, cMuted, chartH);
    drawTLChart(_TR("frame time, ms", "время кадра, мс"), tlValFrameMs, cMuted, chartH);
    drawTLChart(_TR("LBM time, ms", "время LBM, мс"), tlValLbmMs, cAccent, chartH);
    drawTLChart(_TR("lift Y, N", "подъёмная Y, Н"), tlValLiftY, cOk, chartH);
    drawTLChart(_TR("|drag|, N", "|сопротивление|, Н"), tlValDragLen, cErr, chartH);
    drawTLChart(_TR("TKE, m2/s2", "TKE, м2/с2"), tlValTke, cAccent, chartH);
    drawTLChart(_TR("LBM residual (RMS drho)", "остаток LBM (RMS drho)"), tlValResidual, cAccent, chartH);
    drawTLChart(_TR("max velocity, m/s", "макс. скорость, м/с"), tlValVmax, cMuted, chartH);
    drawTLChart(_TR("particles drawn", "частиц рисуется"), tlValDrawn, cMuted, chartH);
    drawTLChart(_TR("NaN/Inf count", "счётчик NaN/Inf"), tlValNonFinite, cErr, chartH);
    drawTLChart(_TR("LBM anomalies (neg/replaced populations)", "аномалии LBM (минус/замены популяций)"),
                tlValLbmAnomaly, cWarn, chartH);
    drawTLChart(_TR("physics tick rate, Hz", "частота тактов физики, Гц"),
                tlValPhysHz, cAccent, chartH);
    ImGui::EndChild();

    if (tlShowField && chartsW < totalW) {
        ImGui::SameLine();
        ImGui::BeginChild("##tlField", ImVec2(0, body), false);
        std::vector<unsigned char> field;
        float lo = -2.0f, hi = 2.0f;
        long long usedFrame = 0;
        if (timelapseFieldForFrame(frameNo, &field, &lo, &hi, &usedFrame)) {
            ImGui::Text("%s %lld  |  Cp %.2f … %.2f", _TR("field snapshot of frame", "снимок поля кадра"),
                        usedFrame, lo, hi);
            // размер ячейки подбираем по доступной площади: три среза в ряд
            const int R = timelapseFieldRes();
            float availW = ImGui::GetContentRegionAvail().x;
            float availH = ImGui::GetContentRegionAvail().y - 24.0f;
            float cell = (availW / 3.0f - 10.0f) / (float)R;
            float cellH = (availH - 30.0f) / (float)R;
            if (cellH < cell) cell = cellH;
            if (cell < 2.0f) cell = 2.0f;
            if (cell > 18.0f) cell = 18.0f;
            drawTLFieldSlice(field, lo, hi, 0, _TR("XY", "XY"), cell);
            ImGui::SameLine();
            drawTLFieldSlice(field, lo, hi, 1, _TR("XZ", "XZ"), cell);
            ImGui::SameLine();
            drawTLFieldSlice(field, lo, hi, 2, _TR("YZ", "YZ"), cell);
            ImGui::TextDisabled("%s", _TR("Grey cells: solid body or outside the domain.",
                                          "Серые ячейки: твёрдое тело или вне расчётной области."));
        } else {
            ImGui::TextWrapped("%s", _TR("No field snapshot for this frame. Snapshots are taken every N frames (slider in the panel); N = 0 disables them.",
                                         "Для этого кадра нет снимка поля. Снимки делаются каждый N-й кадр (ползунок в панели); N = 0 отключает их."));
        }
        ImGui::EndChild();
    }

    // ---------- Показания кадра под курсором: таблица вместо сплошного текста ----------
    if (ImGui::BeginTable("##tlReadout", 6, ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg)) {
        struct Cell { const char* name; char val[40]; };
        Cell cells[12];
        std::snprintf(cells[0].val, 40, "%.1f", f.fps);            cells[0].name = "FPS";
        std::snprintf(cells[1].val, 40, "%.2f ms", f.frameMs);     cells[1].name = _TR("frame", "кадр");
        std::snprintf(cells[2].val, 40, "%.2f ms", f.lbmMs);       cells[2].name = "LBM";
        std::snprintf(cells[3].val, 40, "%d", f.lbmStep);          cells[3].name = _TR("LBM step", "шаг LBM");
        std::snprintf(cells[4].val, 40, "%.5f", f.lbmRho);         cells[4].name = "rho";
        std::snprintf(cells[5].val, 40, "%.3f", f.lbmVmax);        cells[5].name = _TR("vmax, m/s", "vmax, м/с");
        std::snprintf(cells[6].val, 40, "%.3e", f.lbmTke);         cells[6].name = _TR("TKE", "TKE");
        std::snprintf(cells[7].val, 40, "%.2e", f.residualRho);    cells[7].name = _TR("residual", "остаток");
        std::snprintf(cells[8].val, 40, "%.3f N", f.lift[1]);      cells[8].name = _TR("lift Y", "подъёмная Y");
        std::snprintf(cells[9].val, 40, "%.3f N",
                      std::sqrt(f.drag[0]*f.drag[0] + f.drag[1]*f.drag[1] + f.drag[2]*f.drag[2]));
        cells[9].name = _TR("|drag|", "|сопр.|");
        std::snprintf(cells[10].val, 40, "%d", f.drawn);           cells[10].name = _TR("particles", "частиц");
        std::snprintf(cells[11].val, 40, "%d", f.nonfinite);       cells[11].name = "NaN/Inf";
        for (int row = 0; row < 2; ++row) {
            ImGui::TableNextRow();
            for (int k = 0; k < 6; ++k) {
                const Cell& c = cells[row * 6 + k];
                ImGui::TableNextColumn();
                ImGui::TextDisabled("%s", c.name);
                ImGui::SameLine(0.0f, 4.0f);
                bool bad = (k == 5 && row == 1) && f.nonfinite > 0;
                if (bad) ImGui::TextColored(palTL.errCol, "%s", c.val);
                else     ImGui::TextUnformatted(c.val);
            }
        }
        ImGui::EndTable();
    }
    if (f.nonfinite > 0)
        ImGui::TextColored(palTL.errCol, "%s",
                           _TR("This frame had non-finite values: the physics was unstable here.",
                               "В этом кадре были неконечные значения: физика здесь теряла устойчивость."));
    if (!g_lastTimelapsePath.empty())
        ImGui::TextDisabled("CSV: %s", g_lastTimelapsePath.c_str());

    ImGui::End();
}


} // namespace aeros_ui_int
