#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#endif

#include <glad/glad.h>

#include <chrono>
#include <cstring>
#include <ctime>
#include <fstream>
#include <iomanip>
#include <sstream>
#include <string>
#include <vector>

#include "app/app_export.h"
#include "globals.h"
#include "png_writer.h"
#include "thermal_lbm.h"
#include "settings_store.h"
#include "ui.h"
#include "ui_layout.h"
#include "version.h"
#include "debug_log.h"
#include "lbm.h"

bool saveScreenshotPNG(const std::string& path) {
    if (display_w <= 0 || display_h <= 0) return false;
    const int w = display_w;
    const int h = display_h;
    std::vector<unsigned char> rgba((size_t)w * (size_t)h * 4u);
    glPixelStorei(GL_PACK_ALIGNMENT, 1);
    glReadPixels(0, 0, w, h, GL_RGBA, GL_UNSIGNED_BYTE, rgba.data());
    for (size_t i = 3; i < rgba.size(); i += 4) rgba[i] = 255u;
    return aeros_png::writePNG_RGBA(path, w, h, rgba.data(), true);
}

bool saveScreenshotBMP(const std::string& path) {
    if (display_w <= 0 || display_h <= 0) return false;
    int w = display_w;
    int h = display_h;
    std::vector<unsigned char> pixels(3 * w * h);
    glReadPixels(0, 0, w, h, GL_BGR, GL_UNSIGNED_BYTE, pixels.data());
    std::vector<unsigned char> flipped(3 * w * h);
    for (int y = 0; y < h; ++y) {
        std::memcpy(flipped.data() + y * 3 * w, pixels.data() + (h - 1 - y) * 3 * w, 3 * w);
    }
    int filesize = 54 + 3 * w * h;
    unsigned char header[54] = {0};
    header[0] = 'B'; header[1] = 'M';
    header[2] = filesize & 0xFF; header[3] = (filesize >> 8) & 0xFF; header[4] = (filesize >> 16) & 0xFF; header[5] = (filesize >> 24) & 0xFF;
    header[10] = 54;
    header[14] = 40;
    header[18] = w & 0xFF; header[19] = (w >> 8) & 0xFF; header[20] = (w >> 16) & 0xFF; header[21] = (w >> 24) & 0xFF;
    header[22] = h & 0xFF; header[23] = (h >> 8) & 0xFF; header[24] = (h >> 16) & 0xFF; header[25] = (h >> 24) & 0xFF;
    header[26] = 1; header[28] = 24;
    std::ofstream f(path, std::ios::binary);
    if (!f) return false;
    f.write((char*)header, 54);
    f.write((char*)flipped.data(), 3 * w * h);
    return f.good();
}

std::string generateTimestampFilename(const std::string& prefix, const std::string& ext) {
    auto now = std::chrono::system_clock::now();
    std::time_t t = std::chrono::system_clock::to_time_t(now);
    std::tm tm;
#ifdef _WIN32
    localtime_s(&tm, &t);
#else
    localtime_r(&t, &tm);
#endif
    std::ostringstream oss;
    oss << prefix << "_" << std::put_time(&tm, "%Y%m%d_%H%M%S") << ext;
    return oss.str();
}

bool exportForcesCSV(const std::string& path) {
    std::ofstream f(path);
    if (!f) return false;
    f << "Parameter,Value,Unit\n";
    f << "FlowSpeed," << flowSpeed << ",m/s\n";
    f << "Altitude," << altitude << ",m\n";
    f << "AirDensity," << airDensity << ",kg/m3\n";
    f << "AirPressure," << airPressure << ",Pa\n";
    f << "Temperature," << airTemperature << ",K\n";
    f << "SpeedOfSound," << speedOfSound << ",m/s\n";
    f << "Mach," << (flowSpeed / (speedOfSound + 1e-6f)) << ",\n";
    f << "Reynolds," << aeroReNumber << ",\n";
    f << "RefArea," << aeroRefArea << ",m2\n";
    float q = 0.5f * airDensity * flowSpeed * flowSpeed;
    f << "DynamicPressure," << q << ",Pa\n";
    f << "Drag," << dragMagnitude << ",N\n";
    f << "Lift," << liftMagnitude << ",N\n";
    float Cd = (q > 1e-6f && aeroRefArea > 1e-6f) ? dragMagnitude / (q * aeroRefArea) : 0;
    float Cl = (q > 1e-6f && aeroRefArea > 1e-6f) ? liftMagnitude / (q * aeroRefArea) : 0;
    f << "Cd," << Cd << ",\n";
    f << "Cl," << Cl << ",\n";
    f << "L/D," << liftToDragRatio << ",\n";
    f << "Moment," << momentMagnitude << ",Nm\n";
    f << "CoP_X," << centerOfPressure.x << ",m\n";
    f << "CoP_Y," << centerOfPressure.y << ",m\n";
    f << "CoP_Z," << centerOfPressure.z << ",m\n";
    f << "Azimuth," << flowAzimuth << ",deg\n";
    f << "Elevation," << flowElevation << ",deg\n";
    f << "LBM_Enabled," << (lbmParams.enabled ? 1 : 0) << ",\n";
    f << "LBM_Steps," << lbmCurrentStep << ",\n";
    f << "LBM_Reynolds," << lbmReynolds << ",\n";
    f << "LBM_Reynolds_Lattice," << lbmReynoldsLB << ",\n";
    f << "LBM_Tau," << lbmParams.tau << ",\n";
    f << "LBM_TKE," << lbmTKE << ",\n";
    return f.good();
}

bool saveSettings(const std::string& path) {
    std::ofstream f(path);
    if (!f) return false;
    f << "# Aeros Engine v" AEROS_VERSION_STRING " Settings\n";
    settingsWrite(f);
    uiLayoutWrite(f, uiLayoutState());
    return f.good();
}

bool loadSettings(const std::string& path) {
    std::ifstream f(path);
    if (!f) return false;
    std::string line;
    int applied = 0, unknown = 0, broken = 0;
    while (std::getline(f, line)) {
        const std::string t = settingsTrim(line);
        if (t.empty() || t[0] == '#') continue;
        const size_t pos = t.find('=');
        if (pos == std::string::npos) { ++broken; continue; }
        const std::string key = settingsTrim(t.substr(0, pos));
        const std::string val = settingsTrim(t.substr(pos + 1));
        if (uiLayoutApplyValue(uiLayoutState(), key, val)) { ++applied; continue; }
        const int r = settingsApplyLine(t);
        if (r == 1) ++applied;
        else if (r == 0) ++unknown;
        else ++broken;
    }
    if (unknown > 0 || broken > 0)
        DBG_WARN("настройки: применено %d, неизвестных ключей %d, испорченных строк %d",
                 applied, unknown, broken);
    else
        DBG_INFO("настройки: применено ключей %d", applied);
    return true;
}
