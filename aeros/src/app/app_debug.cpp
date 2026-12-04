#include "app/app_debug.h"

#include <cmath>
#include <cstdio>
#include <vector>

#include "globals.h"
#include "atmosphere.h"
#include "test_mode.h"
#include "phys_clock.h"
#include "version.h"
#include "debug_log.h"
#include "timelapse.h"
#include "render_backend.h"
#include "lbm.h"
#include "cuda_api.h"
#include "lite_config.h"
#include "flow_field.h"

std::string g_debugModelPath;
std::string g_debugGLInfo;
int         g_debugMSAA = 0;
long long   g_debugFrameCounter = 0;

void collectDebugFacts() {
    char buf[512];

    const char* buildKind = "полная (OpenGL/Vulkan + CUDA-бэкенд)";
#ifdef CPU_ONLY
    buildKind = "CPU_ONLY — собрано без CUDA";
#endif
    debugLogAddFact("Версия", "Aeros Engine", AEROS_VERSION_FULL);
    debugLogAddFact("Версия", "Тип сборки", buildKind);
#ifdef AEROS_LITE
    debugLogAddFact("Версия", "Профиль", "Lite (облегчённая сборка)");
#endif
    debugLogAddFact("Версия", "Рендерер", getRendererName() ? getRendererName() : "не определён");
    debugLogAddFact("Версия", "Потоков OpenMP", std::to_string(perfOpenMPThreads));

    debugLogAddFact("Бэкенд", "Выбран в настройках", useCUDA ? "CUDA (GPU)" : "CPU");
    debugLogAddFact("Бэкенд", "Бинарь собран с CUDA", g_cudaInfo.compiledWithCuda ? "да" : "нет (CPU_ONLY)");
    debugLogAddFact("Бэкенд", "Устройств NVIDIA найдено", std::to_string(g_cudaInfo.deviceCount));
    debugLogAddFact("Бэкенд", "Имя GPU", g_cudaInfo.deviceName[0] ? g_cudaInfo.deviceName : "не определено");
    std::snprintf(buf, sizeof(buf), "compute %d.%d, память %lld МБ",
                  g_cudaInfo.ccMajor, g_cudaInfo.ccMinor, g_cudaInfo.totalMemoryMB);
    debugLogAddFact("Бэкенд", "Характеристики GPU", buf);
    std::snprintf(buf, sizeof(buf), "драйвер CUDA %d.%d, среда выполнения CUDA %d.%d",
                  g_cudaInfo.driverVersion / 1000, (g_cudaInfo.driverVersion % 1000) / 10,
                  g_cudaInfo.runtimeVersion / 1000, (g_cudaInfo.runtimeVersion % 1000) / 10);
    debugLogAddFact("Бэкенд", "Версии CUDA", buf);
    debugLogAddFact("Бэкенд", "Тестовое ядро на GPU выполнилось", g_cudaInfo.usable ? "да" : "нет");
    if (g_cudaInfo.lastError != 0)
        debugLogAddFact("Бэкенд", "Код последней ошибки CUDA", std::to_string(g_cudaInfo.lastError));
    debugLogAddFact("Бэкенд", "Вывод диагностики",
                    g_cudaStatusText.empty() ? std::string("(проба не выполнялась)") : g_cudaStatusText);
    debugLogAddFact("Бэкенд", "Откатов GPU на CPU за сессию", std::to_string(g_debugCudaFallbacks));

    debugLogAddFact("Рендерер", "OpenGL",
                    g_debugGLInfo.empty() ? std::string("(Vulkan или строки GL не получены)") : g_debugGLInfo);
    std::snprintf(buf, sizeof(buf), "%d x %d, MSAA=%d, vsync=%s, лимит FPS=%s (%.0f)",
                  display_w, display_h, g_debugMSAA, vsyncEnabled ? "да" : "нет",
                  limitFPS ? "да" : "нет", maxFPS);
    debugLogAddFact("Рендерер", "Окно", buf);
    debugLogAddFact("Рендерер", "FSR", fsrEnabled ? "включён" : "выключен");

    debugLogAddFact("Модель", "Файл", g_debugModelPath.empty() ? std::string("(не загружена)") : g_debugModelPath);
    debugLogAddFact("Модель", "Вершин", std::to_string(modelVertexCount));
    debugLogAddFact("Модель", "Разрешение воксельной сетки", std::to_string(voxelResolution));

    std::snprintf(buf, sizeof(buf), "скорость %.3f м/с, азимут %.1f, возвышение %.1f, масштаб времени %.2f",
                  flowSpeed, flowAzimuth, flowElevation, timeScale);
    debugLogAddFact("Физика", "Поток", buf);
    std::snprintf(buf, sizeof(buf), "частиц %d (рисуется %d, показ %s), линий тока %d (вершин %d, показ %s)",
                  0, 0, "нет",
                  numStreamlines, streamlineVertexCount, showStreamlines ? "да" : "нет");
    debugLogAddFact("Физика", "Частицы и линии тока", buf);
    std::snprintf(buf, sizeof(buf), "LBM %s, сетка %dx%dx%d, шаг %d, шагов на кадр %d",
                  lbmParams.enabled ? "включён" : "выключен", lbmNx, lbmNy, lbmNz,
                  lbmCurrentStep, lbmParams.stepsPerFrame);
    debugLogAddFact("Физика", "LBM", buf);
    {
        float lat = (lbmParams.enabled && lbmInitialized) ? lbmLatticeDtWorld() : 0.0f;
        std::snprintf(buf, sizeof(buf),
                      "%s, %.0f Гц (факт %.1f Гц), во сколько раз выше кадров: %.2f, тактов на кадр: %d, "
                      "предел на кадр: %d, подшагов частиц: %d",
                      physClock.fixed ? "фиксированный такт" : "покадровый режим",
                      physClock.hz, physClock.achievedHz, physClock.displayRatio,
                      physClock.ticks, physClock.maxSubsteps, physClock.particleSubsteps);
        debugLogAddFact("Физика", "Такт физики", buf);
        std::snprintf(buf, sizeof(buf),
                      "шаг решётки %.4f мс, шагов решётки на кадр %d (всего %lld), модельное время %.3f с, "
                      "темп к учтённому времени %.4f, к настоящим часам %.4f, пропущено %.3f с%s",
                      lat * 1000.0f, physClock.latticeSteps, physClock.totalLatticeSteps,
                      physClock.simTime, physClock.timeScale, physClock.wallScale,
                      physClock.droppedTime,
                      physClock.saturated ? ", ОТСТАВАНИЕ (не успеваем)" : "");
        debugLogAddFact("Физика", "Модельное время", buf);
    }
    std::snprintf(buf, sizeof(buf),
                  "rho %.5f, vmax %.4f м/с, TKE %.5f, Re_phys %.1f, Re_LB %.1f (tau %.3f), сходимость %s",
                  lbmAvgRho, lbmMaxVelocityWorld, lbmTKE, lbmReynolds, lbmReynoldsLB, lbmParams.tau,
                  lbmConverged ? "достигнута" : "нет");
    debugLogAddFact("Физика", "Состояние LBM", buf);
    std::snprintf(buf, sizeof(buf), "подъёмная (%.3f; %.3f; %.3f), сопротивление (%.3f; %.3f; %.3f), момент (%.3f; %.3f; %.3f)",
                  liftVector.x, liftVector.y, liftVector.z,
                  dragVector.x, dragVector.y, dragVector.z,
                  momentVector.x, momentVector.y, momentVector.z);
    debugLogAddFact("Физика", "Силы", buf);

    std::snprintf(buf, sizeof(buf), "кадр %.2f мс, LBM %.2f, частицы %.2f, силы %.2f, линии тока %.2f, воксели %.2f",
                  perfFrameMs, perfLBMms, 0.0f, perfForcesMs, perfStreamlinesMs, perfVoxelMs);
    debugLogAddFact("Производительность", "Время подсистем", buf);
    debugLogAddFact("Производительность", "Средний FPS", std::to_string((int)g_currentFPSAverage));
    debugLogAddFact("Производительность", "Кадров отрисовано", std::to_string(g_debugFrameCounter));

    std::snprintf(buf, sizeof(buf), "запись %s, фоновая история %s, ёмкость %d кадров, в буфере %d, снимков поля %d",
                  tlEnabled ? "включена (F7)" : "выключена", tlAutoRecord ? "да" : "нет",
                  tlCapacity, timelapseFrameCount(), timelapseFieldCount());
    debugLogAddFact("Таймлапс", "Состояние", buf);
    std::snprintf(buf, sizeof(buf), "скорость %.2fx, позиция %d, зацикливание %s",
                  tlSpeed, timelapsePlayIndex(), tlLoop ? "да" : "нет");
    debugLogAddFact("Таймлапс", "Воспроизведение", buf);
    std::snprintf(buf, sizeof(buf), "%s, диапазон Cp [%.3f; %.3f], схема %d, давление LBM [%.1f; %.1f] Па",
                  aeroCpAutoRange ? "авто-диапазон" : "ручной диапазон", g_cpLo, g_cpHi,
                  aeroColorMap, lbmPressureMin, lbmPressureMax);
    debugLogAddFact("Карта давления", "Настройка", buf);
    std::snprintf(buf, sizeof(buf), "RMS изменения плотности %.3e, изменение макс. скорости %.3e (за кадр)",
                  lbmResidualRho, lbmResidualU);
    debugLogAddFact("LBM", "Остаток сходимости", buf);
    std::snprintf(buf, sizeof(buf), "отрицательных популяций %lld, заменённых нефизических %lld (за последний шаг)",
                  lbmNegativePops, lbmBadPops);
    debugLogAddFact("LBM", "Аномалии популяций", buf);
    std::snprintf(buf, sizeof(buf),
                  "rho вне [0.5;1.5] %lld, rho NaN %lld, |u|>0.3 ограничено %lld, p NaN %lld, Cp NaN у треугольников %lld",
                  lbmRhoOutOfRange, lbmRhoNonFinite, lbmULimited, lbmPressureNonFinite, aeroCpNonFinite);
    debugLogAddFact("LBM", "Подмены и ограничения за шаг", buf);
    debugLogAddFact("LBM", "Настройки без эффекта", "нет (все видимые настройки работают)");
    std::snprintf(buf, sizeof(buf), "подсеточная вязкость Смагоринского Cs=%.3f, TKE %.3e м2/с2 (модель в решёточных единицах)",
                  lbmParams.smagorinskyC, lbmTKE);
    debugLogAddFact("LBM", "Модель турбулентности", buf);

    std::snprintf(buf, sizeof(buf), "Lite=%s, Ultra-Lite=%s, пресет=%s, авто-качество=%s, энергосбережение=%s",
                  g_isLiteMode ? "да" : "нет", g_isUltraLiteMode ? "да" : "нет",
                  getPresetName(g_currentPreset), g_autoQualityScaling ? "да" : "нет",
                  g_batterySaver ? "да" : "нет");
    debugLogAddFact("Режим качества", "Состояние", buf);
}

void probeCudaAndLog() {
    cudaProbeBackend(&g_cudaInfo);
    g_cudaProbeDone = true;
    g_cudaStatusText = g_cudaInfo.status;
    DBG_INFO("проба CUDA-бэкенда: %s", g_cudaStatusText.c_str());
    debugLogAddFact("Бэкенд", "Вывод диагностики", g_cudaStatusText);
    if (!g_cudaInfo.usable && useCUDA) {
        useCUDA = 0;
        DBG_WARN("CUDA недоступна — расчёт переключён на CPU-бэкенд");
    }
}

void trackParamChangesForJournal() {
    if (!debugLogEnabled() || !debugLogActionsEnabled()) return;

    static const char* kFN[] = {
        "скорость потока (м/с)", "азимут потока", "возвышение потока", "масштаб времени",
        "число Струхаля", "сила следа", "длина следа", "высота (м)", "лимит FPS",
        "скорость камеры", "чувствительность мыши", "скорость автоповорота",
        "турбулентность на входе (LBM)", "высота земли (LBM)"
    };
    static float* kFP[] = {
        &flowSpeed, &flowAzimuth, &flowElevation, &timeScale, &strouhal, &wakeStrength,
        &wakeLength, &altitude, &maxFPS, &cameraSpeedMultiplier, &mouseSensitivity,
        &aeroAutoRotateSpeed, &lbmParams.inletTurbulence, &lbmParams.groundHeight
    };
    static const char* kIN[] = {
        "число линий тока", "разрешение воксельной сетки", "шагов LBM на кадр",
        "сетка LBM X", "сетка LBM Y", "сетка LBM Z", "бэкенд вычислений"
    };
    static int* kIP[] = {
        &numStreamlines, &voxelResolution, &lbmParams.stepsPerFrame,
        &lbmNx, &lbmNy, &lbmNz, &useCUDA
    };
    static const char* kBN[] = {
        "показ модели", "показ давления", "показ линий тока", "LBM включён",
        "периодическая граница по X (LBM)", "конвективный выход (LBM)", "земля (LBM)", "vsync", "лимит FPS",
        "FSR", "авто-качество", "энергосбережение", "отсечение по пирамиде",
        "адаптивный шаг LBM", "автоповорот", "режим полёта", "режим тестов", "Lite", "Ultra-Lite"
    };
    static bool* kBP[] = {
        &showModel, &showPressure, &showStreamlines, &lbmParams.enabled,
        &lbmParams.periodicX, &lbmParams.useConvectiveOutlet, &lbmParams.useGround,
        &vsyncEnabled, &limitFPS, &fsrEnabled, &g_autoQualityScaling, &g_batterySaver,
        &optFrustumCulling, &aeroAdaptiveLBM, &autoRotate,
        &aeroFlightMode, &testModeEnabled, &g_isLiteMode, &g_isUltraLiteMode
    };

    const size_t NF = sizeof(kFP) / sizeof(kFP[0]);
    const size_t NI = sizeof(kIP) / sizeof(kIP[0]);
    const size_t NB = sizeof(kBP) / sizeof(kBP[0]);

    static std::vector<float> prevF;
    static std::vector<int>   prevI;
    static std::vector<char>  prevB;
    static std::vector<double> lastLog;

    if (prevF.size() != NF || prevI.size() != NI || prevB.size() != NB) {
        prevF.resize(NF); prevI.resize(NI); prevB.resize(NB); lastLog.assign(NF + NI + NB, -1e9);
        for (size_t i = 0; i < NF; ++i) prevF[i] = *kFP[i];
        for (size_t i = 0; i < NI; ++i) prevI[i] = *kIP[i];
        for (size_t i = 0; i < NB; ++i) prevB[i] = (*kBP[i]) ? 1 : 0;
        DBG_INFO("журнал действий следит за %zu параметрами", NF + NI + NB);
        return;
    }

    double now = aerosWallTimeSec();
    const double throttle = 0.25;

    for (size_t i = 0; i < NF; ++i) {
        float v = *kFP[i];
        if (!std::isfinite(v)) continue;
        float eps = std::fabs(v) * 0.002f + 1e-4f;
        if (std::fabs(v - prevF[i]) > eps && (now - lastLog[i]) > throttle) {
            debugLogAction("изменён параметр", "%s: %.4f -> %.4f", kFN[i], prevF[i], v);
            prevF[i] = v;
            lastLog[i] = now;
        }
    }
    for (size_t i = 0; i < NI; ++i) {
        int v = *kIP[i];
        if (v == prevI[i]) continue;
        if ((now - lastLog[NF + i]) <= throttle) continue;
        if (i == NI - 1)
            debugLogAction("изменён параметр", "бэкенд вычислений: %s -> %s",
                           prevI[i] ? "CUDA" : "CPU", v ? "CUDA" : "CPU");
        else
            debugLogAction("изменён параметр", "%s: %d -> %d", kIN[i], prevI[i], v);
        prevI[i] = v;
        lastLog[NF + i] = now;
    }
    for (size_t i = 0; i < NB; ++i) {
        char v = (*kBP[i]) ? 1 : 0;
        if (v == prevB[i]) continue;
        debugLogAction("переключено", "%s: %s", kBN[i], v ? "ВКЛ" : "выкл");
        prevB[i] = v;
    }
}
