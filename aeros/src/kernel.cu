#include <cuda_runtime.h>
#include <device_launch_parameters.h>
#include <vector>
#include <iostream>
#include <cmath>
#include <cstdio>
#include <cstring>
#include "flow_params.h"
#include "cuda_api.h"

// =====================================================
// v1.25.0 — диагностика CUDA. Любая ошибка теперь запоминается и отдаётся
// наружу через cudaConsumeError(), чтобы main.cpp/particles.cpp могли
// переключиться на CPU и записать причину в отладочный журнал.
// =====================================================
static char g_cudaErrMsg[768] = {0};
static int  g_cudaErrCode = 0;

// Подсказка по-русски для типовых кодов ошибок CUDA
static const char* cudaHintRu(cudaError_t e) {
    switch (e) {
        case cudaErrorNoDevice:
            return "Система не видит GPU NVIDIA. Проверьте, что карта установлена и стоит драйвер с nvidia.com (а не базовый драйвер Microsoft).";
        case cudaErrorInsufficientDriver:
            return "Драйвер NVIDIA слишком старый для этой сборки CUDA. Обновите драйвер (для CUDA 13.x нужна ветка 580.xx и новее).";
        case cudaErrorCallRequiresNewerDriver:
            return "Этот вызов CUDA требует более нового драйвера NVIDIA. Обновите драйвер с сайта nvidia.com.";
        case cudaErrorStubLibrary:
            return "Загружена библиотека-заглушка CUDA, а не настоящий драйвер. Переустановите драйвер NVIDIA (чистая установка).";
        case cudaErrorNoKernelImageForDevice:
            return "GPU старше Turing (compute capability ниже 7.5): в этой сборке нет машинного кода для такой архитектуры, только PTX для 7.5+. Работает CPU-бэкенд.";
        case cudaErrorDevicesUnavailable:
            return "GPU занят другим процессом или переведён в режим Exclusive. Закройте программы, использующие видеокарту.";
        case cudaErrorMemoryAllocation:
            return "Не хватило памяти GPU для выделения буфера.";
        case cudaErrorInitializationError:
            return "Инициализация CUDA не удалась. Помогает чистая переустановка драйвера NVIDIA (галочка Perform clean installation).";
        case cudaErrorIllegalAddress:
            return "Ядро GPU обратилось к недопустимому адресу. Расчёт прерван, работает CPU-бэкенд — пришлите отладочный отчёт (F10).";
        case cudaErrorLaunchTimeout:
            return "Ядро GPU не завершилось вовремя (сработал TDR Windows). Уменьшите число частиц или разрешение сетки LBM.";
        case cudaErrorLaunchOutOfResources:
            return "Не хватило ресурсов GPU для запуска ядра (память или регистры). Уменьшите число частиц/разрешение сетки.";
        case cudaErrorAssert:
            return "Сработала проверка внутри ядра GPU: физика получила недопустимые данные. Работает CPU-бэкенд.";
        case cudaErrorInvalidDevicePointer:
            return "Передан неверный указатель на память GPU (буфер освобождён или принадлежит другому контексту).";
        case cudaErrorLaunchFailure:
            return "Сбой ядра GPU при выполнении (некорректный адрес или перегрев).";
        case cudaErrorInvalidValue:
            return "Передан неверный параметр в вызов CUDA (обычно нулевой размер буфера).";
        default:
            return "";
    }
}

static void cudaRecordErrorAt(cudaError_t e, const char* file, int line) {
    g_cudaErrCode = (int)e;
    const char* hint = cudaHintRu(e);
    if (hint && hint[0])
        std::snprintf(g_cudaErrMsg, sizeof(g_cudaErrMsg), "%s:%d — %s (код %d). %s",
                      file ? file : "?", line, cudaGetErrorString(e), (int)e, hint);
    else
        std::snprintf(g_cudaErrMsg, sizeof(g_cudaErrMsg), "%s:%d — %s (код %d)",
                      file ? file : "?", line, cudaGetErrorString(e), (int)e);
    std::cerr << "CUDA " << g_cudaErrMsg << std::endl;
}

extern "C" int cudaConsumeError(char* buf, int bufSize) {
    if (g_cudaErrCode == 0) return 0;
    if (buf && bufSize > 0) std::snprintf(buf, (size_t)bufSize, "%s", g_cudaErrMsg);
    int code = g_cudaErrCode;
    g_cudaErrCode = 0;
    g_cudaErrMsg[0] = '\0';
    return code;
}

#define CUDA_CHECK(err) do { cudaError_t e=(err); if(e!=cudaSuccess){ \
    cudaRecordErrorAt(e, __FILE__, __LINE__); return; } } while(0)

#define CUDA_CHECK_RET0(err) do { cudaError_t e=(err); if(e!=cudaSuccess){ \
    cudaRecordErrorAt(e, __FILE__, __LINE__); return 0.0f; } } while(0)

__global__ void addOneKernel(float* d, int n) {
    int i = blockIdx.x * blockDim.x + threadIdx.x;
    if (i < n) d[i] += 1.0f;
}

extern "C" float runCudaTest(const std::vector<float>& in) {
    int n = (int)in.size();
    if (n == 0) return 0.0f;
    float* d;
    CUDA_CHECK_RET0(cudaMalloc(&d, n * sizeof(float)));
    CUDA_CHECK_RET0(cudaMemcpy(d, in.data(), n * sizeof(float), cudaMemcpyHostToDevice));
    int bs = 256, nb = (n + bs - 1) / bs;
    addOneKernel<<<nb, bs>>>(d, n);
    CUDA_CHECK_RET0(cudaGetLastError());
    CUDA_CHECK_RET0(cudaDeviceSynchronize());
    std::vector<float> r(n);
    CUDA_CHECK_RET0(cudaMemcpy(r.data(), d, n * sizeof(float), cudaMemcpyDeviceToHost));
    cudaFree(d);
    float s = 0.0f;
    for (float v : r) s += v;
    return s;
}

// ============ Проба бэкенда (v1.25.0) ============
// Отвечает на вопрос "почему CUDA не работает" честно: перечисляет устройства,
// читает их свойства и выполняет реальное ядро. Без запуска ядра ошибка 209
// (нет кода для этой архитектуры GPU) проявилась бы только внутри физики.
extern "C" void cudaProbeBackend(CudaBackendInfo* out) {
    if (!out) return;
    std::memset(out, 0, sizeof(*out));
    out->compiledWithCuda = 1;
    out->lastError = 0;

    int drv = 0, rt = 0;
    cudaDriverGetVersion(&drv);
    cudaRuntimeGetVersion(&rt);
    out->driverVersion = drv;
    out->runtimeVersion = rt;

    // v1.26.0 — проверка версии драйвера ДО запуска тестового ядра.
    // Сборка сделана на CUDA 13.x: приложения этого семейства работают на
    // драйверах ветки 580 и новее (совместимость внутри мажорной версии).
    // Драйвер, сообщающий CUDA 12.x, не запустит наши ядра, и без этой проверки
    // пользователь видел бы просто «код 35/36» вместо понятной причины.
    if (drv > 0 && drv < 13000) {
        out->usable = 0;
        out->lastError = (int)cudaErrorInsufficientDriver;
        std::snprintf(out->status, sizeof(out->status),
                      "Драйвер NVIDIA поддерживает CUDA %d.%d, а эта сборка требует CUDA 13.x "
                      "(драйвер ветки 580.xx и новее). Обновите драйвер с nvidia.com — "
                      "после этого CUDA заработает без переустановки программы. "
                      "Сейчас расчёт идёт на CPU.",
                      drv / 1000, (drv % 1000) / 10);
        return;
    }

    cudaError_t e = cudaGetDeviceCount(&out->deviceCount);
    out->lastError = (int)e;
    if (e != cudaSuccess) {
        const char* hint = cudaHintRu(e);
        std::snprintf(out->status, sizeof(out->status),
                      "CUDA недоступна: cudaGetDeviceCount вернула %s (код %d). %s",
                      cudaGetErrorString(e), (int)e, hint);
        return;
    }
    if (out->deviceCount <= 0) {
        std::snprintf(out->status, sizeof(out->status),
                      "Устройств NVIDIA не найдено (deviceCount = 0). Драйвер установлен, но GPU не виден: "
                      "проверьте подключение карты и версию драйвера.");
        return;
    }

    cudaDeviceProp prop;
    std::memset(&prop, 0, sizeof(prop));
    e = cudaGetDeviceProperties(&prop, 0);
    if (e == cudaSuccess) {
        out->ccMajor = prop.major;
        out->ccMinor = prop.minor;
        out->totalMemoryMB = (long long)(prop.totalGlobalMem / (1024 * 1024));
        std::snprintf(out->deviceName, sizeof(out->deviceName), "%s", prop.name);
    }

    // Контрольный запуск ядра
    const int n = 4;
    float h[n] = {1.0f, 2.0f, 3.0f, 4.0f};
    float* d = nullptr;
    e = cudaMalloc(&d, n * sizeof(float));
    if (e == cudaSuccess) e = cudaMemcpy(d, h, n * sizeof(float), cudaMemcpyHostToDevice);
    if (e == cudaSuccess) { addOneKernel<<<1, n>>>(d, n); e = cudaGetLastError(); }
    if (e == cudaSuccess) e = cudaDeviceSynchronize();
    if (e == cudaSuccess) e = cudaMemcpy(h, d, n * sizeof(float), cudaMemcpyDeviceToHost);
    if (d) cudaFree(d);
    out->lastError = (int)e;

    if (e == cudaSuccess && h[0] == 2.0f && h[3] == 5.0f) {
        out->usable = 1;
        std::snprintf(out->status, sizeof(out->status),
                      "CUDA работает: %s, compute %d.%d, %lld МБ, GPU в системе: %d, "
                      "драйвер CUDA %d.%d, среда выполнения %d.%d.",
                      out->deviceName, out->ccMajor, out->ccMinor, out->totalMemoryMB,
                      out->deviceCount, drv / 1000, (drv % 1000) / 10, rt / 1000, (rt % 1000) / 10);
    } else {
        out->usable = 0;
        const char* hint = cudaHintRu(e);
        std::snprintf(out->status, sizeof(out->status),
                      "GPU найден (%s, compute %d.%d), но тестовое ядро не выполнилось: %s (код %d). %s",
                      out->deviceName[0] ? out->deviceName : "имя неизвестно",
                      out->ccMajor, out->ccMinor, cudaGetErrorString(e), (int)e, hint);
    }
}

// ============ SDF на GPU ============
float* g_dDist = nullptr;

// ============ SDF-семплинг ============
__device__ bool sampleSDF(float3 p, float* dist, int nx, int ny, int nz,
                          float mnX, float mnY, float mnZ,
                          float csX, float csY, float csZ, float* outD)
{
    if (!dist) { *outD = 1000.0f; return false; }
    // v1.26.0: floorf, а не усечение. При (int)(-0.4) = 0 частица вне области
    // читала ячейку у противоположного края и получала ложное столкновение —
    // та же ошибка, что была в CPU-коде (particles.cpp, voxel_grid.cpp).
    int ix = (int)floorf((p.x - mnX) / csX);
    int iy = (int)floorf((p.y - mnY) / csY);
    int iz = (int)floorf((p.z - mnZ) / csZ);
    if (ix < 0 || ix >= nx || iy < 0 || iy >= ny || iz < 0 || iz >= nz) {
        *outD = 1000.0f;
        return false;
    }
    // v1.34.0 — поле расстояний в МЕТРАХ, как его строит voxel_grid.cpp
    // (инициализация поверхности ±0.5*ячейки, веса соседей в метрах).
    // Здесь стояло умножение на csX: расстояние уменьшалось в 1/cs раз, и
    // зоны влияния/выталкивание зависели от разрешения сетки, а частицы
    // проникали внутрь тела почти без сопротивления. Умножения быть не должно.
    *outD = dist[(iz*ny + iy)*nx + ix];
    return true;
}

__device__ float3 sdfNormal(float3 p, float* dist, int nx, int ny, int nz,
                            float mnX, float mnY, float mnZ,
                            float csX, float csY, float csZ)
{
    if (!dist) return make_float3(0, 1, 0);
    int ix = (int)((p.x - mnX) / csX);
    int iy = (int)((p.y - mnY) / csY);
    int iz = (int)((p.z - mnZ) / csZ);
    if (ix <= 0 || ix >= nx-1 || iy <= 0 || iy >= ny-1 || iz <= 0 || iz >= nz-1)
        return make_float3(0, 1, 0);

    float dx = dist[(iz*ny + iy)*nx + (ix+1)] - dist[(iz*ny + iy)*nx + (ix-1)];
    float dy = dist[(iz*ny + (iy+1))*nx + ix] - dist[(iz*ny + (iy-1))*nx + ix];
    float dz = dist[((iz+1)*ny + iy)*nx + ix] - dist[((iz-1)*ny + iy)*nx + ix];
    float len = sqrtf(dx*dx + dy*dy + dz*dz);
    if (len < 1e-6f) return make_float3(0, 1, 0);
    return make_float3(dx/len, dy/len, dz/len);
}

// ============ Поле скоростей на основе SDF — улучшено v1.1.0 ============
__device__ float3 baseFlowSDF(float3 p, FlowParams prm, float* dDist) {
    float3 v = make_float3(prm.vx, prm.vy, prm.vz);
    float vmag = sqrtf(prm.vx*prm.vx + prm.vy*prm.vy + prm.vz*prm.vz);
    if (vmag < 1e-4f) vmag = 1e-4f;

    if (!dDist || prm.gridNx <= 0) return v;

    float d;
    bool ok = sampleSDF(p, dDist, prm.gridNx, prm.gridNy, prm.gridNz,
                       prm.gridMinX, prm.gridMinY, prm.gridMinZ,
                       prm.cellSizeX, prm.cellSizeY, prm.cellSizeZ, &d);
    if (!ok) return v;
    if (d <= 0.0f) {
        // Внутри — сильно уменьшаем
        return make_float3(v.x*0.1f, v.y*0.1f, v.z*0.1f);
    }

    float3 n = sdfNormal(p, dDist, prm.gridNx, prm.gridNy, prm.gridNz,
                        prm.gridMinX, prm.gridMinY, prm.gridMinZ,
                        prm.cellSizeX, prm.cellSizeY, prm.cellSizeZ);

    float k = 2.5f * prm.cellSizeX;
    float factor = expf(-d / k);
    if (factor < 1e-4f) return v;

    float vn = v.x*n.x + v.y*n.y + v.z*n.z;
    if (vn < 0.0f) {
        v.x -= factor * vn * n.x;
        v.y -= factor * vn * n.y;
        v.z -= factor * vn * n.z;
    } else {
        v.x -= factor * 0.3f * vn * n.x;
        v.y -= factor * 0.3f * vn * n.y;
        v.z -= factor * 0.3f * vn * n.z;
    }

    if (d < 6.0f * prm.cellSizeX) {
        float distNorm = d / (6.0f * prm.cellSizeX);
        float boundaryFactor = 1.0f - 0.4f * expf(-distNorm * 3.0f);

        float3 v_n = make_float3(n.x * (v.x*n.x + v.y*n.y + v.z*n.z),
                                 n.y * (v.x*n.x + v.y*n.y + v.z*n.z),
                                 n.z * (v.x*n.x + v.y*n.y + v.z*n.z));
        float3 v_t = make_float3(v.x - v_n.x, v.y - v_n.y, v.z - v_n.z);
        float vtMag = sqrtf(v_t.x*v_t.x + v_t.y*v_t.y + v_t.z*v_t.z);
        if (vtMag > 1e-6f) {
            float dTmp = (distNorm - 0.3f) * 2.5f;
            float boostProfile = expf(-dTmp * dTmp);
            float tangentialBoost = boostProfile * 0.6f;
            v_t.x *= (1.0f + tangentialBoost);
            v_t.y *= (1.0f + tangentialBoost);
            v_t.z *= (1.0f + tangentialBoost);
            v.x = v_n.x * boundaryFactor + v_t.x;
            v.y = v_n.y * boundaryFactor + v_t.y;
            v.z = v_n.z * boundaryFactor + v_t.z;
        } else {
            v.x *= boundaryFactor;
            v.y *= boundaryFactor;
            v.z *= boundaryFactor;
        }
    }

    return v;
}

// ============ Вихревая дорожка — улучшено v1.1.0 ============
__device__ float3 wakeField(float3 p, FlowParams prm) {
    float vmag = sqrtf(prm.vx*prm.vx + prm.vy*prm.vy + prm.vz*prm.vz);
    float3 w = make_float3(0.0f, 0.0f, 0.0f);
    if (vmag < 1e-4f) return w;

    float dx = prm.vx / vmag, dy = prm.vy / vmag, dz = prm.vz / vmag;
    float rx = p.x - prm.centerX;
    float ry = p.y - prm.centerY;
    float rz = p.z - prm.centerZ;
    float along = rx*dx + ry*dy + rz*dz;
    float px = rx - along*dx, py = ry - along*dy, pz = rz - along*dz;
    float perp = sqrtf(px*px + py*py + pz*pz);
    if (perp < 1e-4f) perp = 1e-4f;

    float D = 2.0f * fmaxf(prm.radiusY, prm.radiusZ);
    if (D < 1e-4f) D = 0.5f;
    if (along < D * 0.3f || along > prm.wakeLength) return w;

    float decay = expf(-(along - D*0.3f) / (prm.wakeLength * 0.5f));
    float wakeWidth = D * (0.5f + 0.5f * along / prm.wakeLength);
    float width = expf(-perp*perp / (wakeWidth*wakeWidth*1.2f));
    float pnx = px/perp, pny = py/perp, pnz = pz/perp;

    float vtx = dy*pnz - dz*pny;
    float vty = dz*pnx - dx*pnz;
    float vtz = dx*pny - dy*pnx;

    float omega = 6.2831853f * prm.strouhal * vmag / D;
    float phase = omega * prm.time - along * 1.5f;
    float amp = prm.wakeStrength * decay * width * vmag * 0.8f;

    float sinPhase = sinf(phase);
    float side = (sinf(phase * 0.5f) > 0) ? 1.0f : -1.0f;
    w.x += amp * sinPhase * vtx * side;
    w.y += amp * sinPhase * vty * side;
    w.z += amp * sinPhase * vtz * side;

    // Дефицит скорости
    float deficit = 0.3f * decay * width;
    w.x -= prm.vx * deficit;
    w.y -= prm.vy * deficit;
    w.z -= prm.vz * deficit;

    float lat = amp * 0.3f * cosf(phase);
    w.x += lat * pnx;
    w.y += lat * pny;
    w.z += lat * pnz;

    float turbScale = 0.15f * amp;
    float turbX = turbScale * sinf(prm.time*4.3f + along*2.1f + perp*3.7f + p.x*1.3f);
    float turbY = turbScale * sinf(prm.time*3.7f + along*2.8f + perp*4.1f + p.y*1.7f);
    float turbZ = turbScale * sinf(prm.time*5.1f + along*1.9f + perp*3.3f + p.z*1.1f);
    w.x += turbX;
    w.y += turbY;
    w.z += turbZ;

    return w;
}

__device__ float3 fullField(float3 p, FlowParams prm, float* dDist) {
    float3 v = baseFlowSDF(p, prm, dDist);
    float3 w = wakeField(p, prm);
    return make_float3(v.x + w.x, v.y + w.y, v.z + w.z);
}

// ============ Ядра ============

// Начальное условие скорости: частицы вносятся потоком, поэтому стартуют
// увлечёнными (v = поток), а не с нуля — иначе первый кадр даёт бросок.
__global__ void initVelocitiesKernel(float3* vel, int n, FlowParams prm)
{
    int i = blockIdx.x * blockDim.x + threadIdx.x;
    if (i >= n) return;
    vel[i] = make_float3(prm.vx, prm.vy, prm.vz);
}

// v1.34.0 — ядро шага частицы.
//
// Что изменилось и почему:
//  1) скорость частицы хранится в отдельном буфере и живёт между кадрами.
//     Раньше v было просто скоростью жидкости в точке (трассер без инерции):
//     частица не могла отставать от потока, а «столкновительная» velocity
//     использовалась только для цвета и терялась к следующему кадру;
//  2) шаг — аналитическое решение уравнения с линеаризованным сопротивлением:
//         v+ = vEq + (v - vEq) e^(-dt/tau),  vEq = vFluid + tau*g_eff
//         x+ = x + vEq dt + (v - vEq) tau (1 - e^(-dt/tau))
//     Для 20 мкм dt/tau ~ 3.4, и явная схема здесь неустойчива;
//  3) при ударе о поверхность больше нет множителя slideBoost = 1.2..2.0,
//     который ДОБАВЛЯЛ энергию: касательная скорость могла вырасти почти вдвое
//     от одного касания. Теперь нормальная составляющая гасится (e = 0.1),
//     касательная — с трением 0.85, без источников энергии.
__device__ __forceinline__ float dragCdSphere(float Re)
{
    if (Re < 1e-6f) return 0.0f;
    if (Re < 0.1f) return 24.0f / Re;
    if (Re < 1.0f) return (24.0f / Re) * (1.0f + 0.15f * powf(Re, 0.687f));
    if (Re < 1000.0f)
        return (24.0f / Re) * (1.0f + 0.15f * powf(Re, 0.687f)) +
               0.42f / (1.0f + 42500.0f * powf(Re, -1.16f));
    if (Re < 2e5f) return 0.44f;
    return 0.1f;
}


// ============ Давление (с эффектом разрежения за кормой) ============
// =====================================================
// v1.26.0 — цветовая карта давления на устройстве.
// Точная копия getRealisticPressureColor() из lbm.cpp: устройство не может
// вызывать хост-функции, поэтому логика продублирована, но параметры
// (диапазон Cp и номер схемы) приходят в FlowParams — значит CPU и GPU красят
// одинаково при любом бэкенде. Определения обязаны стоять ДО pressureKernel:
// nvcc, как и любой компилятор C++, не знает имён, объявленных ниже по файлу
// (именно так в первой попытке v1.26.0 сорвалась сборка x64).
// =====================================================
__device__ inline float3 mixD(const float3& a, const float3& b, float k) {
    return make_float3(a.x + (b.x - a.x) * k,
                       a.y + (b.y - a.y) * k,
                       a.z + (b.z - a.z) * k);
}

// Опорные цвета заданы явными ветвлениями, без локальных массивов и указателей:
// массив с переменным индексом в device-коде уходит в локальную память, а
// передача указателя на локальный массив в __device__-функцию — ровно тот случай,
// на котором nvcc может отказаться компилировать файл. Арифметика здесь даёт те
// же сегменты, что и rampColor() на хосте (4 опорных цвета = 3 равных отрезка,
// 5 опорных цветов = 4 отрезка), поэтому цвета CPU и GPU совпадают.
__device__ inline float3 coldRampD(float s, bool coolwarm) {
    // s: 0 — нейтральный цвет (Cp = 0), 1 — самое сильное разрежение
    const float3 n = make_float3(0.93f, 0.93f, 0.95f);
    if (s <= 0.0f) return n;
    if (s >= 1.0f) return coolwarm ? make_float3(0.09f, 0.15f, 0.58f)
                                   : make_float3(0.03f, 0.10f, 0.60f);
    if (coolwarm) {
        const float3 a = make_float3(0.60f, 0.79f, 0.92f);
        const float3 b = make_float3(0.26f, 0.45f, 0.80f);
        const float3 c = make_float3(0.09f, 0.15f, 0.58f);
        if (s < 0.3333333f) return mixD(n, a, s * 3.0f);
        if (s < 0.6666667f) return mixD(a, b, (s - 0.3333333f) * 3.0f);
        return mixD(b, c, (s - 0.6666667f) * 3.0f);
    }
    const float3 a = make_float3(0.55f, 0.82f, 0.94f);
    const float3 b = make_float3(0.15f, 0.45f, 0.85f);
    const float3 c = make_float3(0.03f, 0.10f, 0.60f);
    if (s < 0.3333333f) return mixD(n, a, s * 3.0f);
    if (s < 0.6666667f) return mixD(a, b, (s - 0.3333333f) * 3.0f);
    return mixD(b, c, (s - 0.6666667f) * 3.0f);
}

__device__ inline float3 hotRampD(float s, bool coolwarm) {
    // s: 0 — нейтральный цвет (Cp = 0), 1 — самое сильное сжатие
    const float3 n = make_float3(0.93f, 0.93f, 0.95f);
    if (s <= 0.0f) return n;
    if (s >= 1.0f) return coolwarm ? make_float3(0.55f, 0.02f, 0.10f)
                                   : make_float3(0.72f, 0.05f, 0.05f);
    if (coolwarm) {
        const float3 a = make_float3(0.96f, 0.70f, 0.60f);
        const float3 b = make_float3(0.86f, 0.30f, 0.22f);
        const float3 c = make_float3(0.55f, 0.02f, 0.10f);
        if (s < 0.3333333f) return mixD(n, a, s * 3.0f);
        if (s < 0.6666667f) return mixD(a, b, (s - 0.3333333f) * 3.0f);
        return mixD(b, c, (s - 0.6666667f) * 3.0f);
    }
    const float3 a = make_float3(1.00f, 0.85f, 0.35f);
    const float3 b = make_float3(0.96f, 0.45f, 0.10f);
    const float3 c = make_float3(0.72f, 0.05f, 0.05f);
    if (s < 0.3333333f) return mixD(n, a, s * 3.0f);
    if (s < 0.6666667f) return mixD(a, b, (s - 0.3333333f) * 3.0f);
    return mixD(b, c, (s - 0.6666667f) * 3.0f);
}

__device__ inline float3 viridisRampD(float t) {
    const float3 c0 = make_float3(0.267f, 0.004f, 0.329f);
    const float3 c1 = make_float3(0.229f, 0.322f, 0.545f);
    const float3 c2 = make_float3(0.127f, 0.566f, 0.550f);
    const float3 c3 = make_float3(0.550f, 0.790f, 0.350f);
    const float3 c4 = make_float3(0.993f, 0.906f, 0.144f);
    if (t <= 0.0f) return c0;
    if (t >= 1.0f) return c4;
    if (t < 0.25f) return mixD(c0, c1, t * 4.0f);
    if (t < 0.50f) return mixD(c1, c2, (t - 0.25f) * 4.0f);
    if (t < 0.75f) return mixD(c2, c3, (t - 0.50f) * 4.0f);
    return mixD(c3, c4, (t - 0.75f) * 4.0f);
}

__device__ inline float3 plasmaRampD(float t) {
    const float3 c0 = make_float3(0.050f, 0.030f, 0.528f);
    const float3 c1 = make_float3(0.494f, 0.012f, 0.658f);
    const float3 c2 = make_float3(0.798f, 0.280f, 0.470f);
    const float3 c3 = make_float3(0.973f, 0.585f, 0.254f);
    const float3 c4 = make_float3(0.940f, 0.975f, 0.131f);
    if (t <= 0.0f) return c0;
    if (t >= 1.0f) return c4;
    if (t < 0.25f) return mixD(c0, c1, t * 4.0f);
    if (t < 0.50f) return mixD(c1, c2, (t - 0.25f) * 4.0f);
    if (t < 0.75f) return mixD(c2, c3, (t - 0.50f) * 4.0f);
    return mixD(c3, c4, (t - 0.75f) * 4.0f);
}

__device__ inline float3 pressureColorD(float cp, float lo, float hi, int colorMap) {
    if (!(cp == cp)) cp = 0.0f;                     // NaN
    if (!(hi - lo > 1e-4f)) { lo = -2.0f; hi = 2.0f; }

    if (colorMap == 1 || colorMap == 2) {
        float t = (cp - lo) / (hi - lo);
        t = fminf(fmaxf(t, 0.0f), 1.0f);
        return (colorMap == 1) ? viridisRampD(t) : plasmaRampD(t);
    }

    const bool coolwarm = (colorMap == 3);
    if (cp <= 0.0f) {
        float s = (lo < -1e-6f) ? fminf(fmaxf(cp / lo, 0.0f), 1.0f) : 0.0f;
        return coldRampD(s, coolwarm);
    }
    float s = (hi > 1e-6f) ? fminf(fmaxf(cp / hi, 0.0f), 1.0f) : 0.0f;
    return hotRampD(s, coolwarm);
}

__global__ void pressureKernel(float3* verts, float3* nrms, float3* outCol,
                                int n, FlowParams prm, float* dDist)
{
    int i = blockIdx.x * blockDim.x + threadIdx.x;
    if (i >= n) return;
    float3 p = verts[i];
    float3 v = fullField(p, prm, dDist);
    float speed = sqrtf(v.x*v.x + v.y*v.y + v.z*v.z);
    float vinf = sqrtf(prm.vx*prm.vx + prm.vy*prm.vy + prm.vz*prm.vz);
    if (vinf < 1e-4f) vinf = 1e-4f;

    float speedRatio = speed / vinf;
    float cp = 1.0f - speedRatio*speedRatio;

    // Разрежение за кормой (wake suction)
    float rx = p.x - prm.centerX;
    float ry = p.y - prm.centerY;
    float rz = p.z - prm.centerZ;
    float fl = 1.0f / vinf;
    float along = rx*(prm.vx*fl) + ry*(prm.vy*fl) + rz*(prm.vz*fl);
    float D = 2.0f * fmaxf(prm.radiusY, prm.radiusZ);
    if (along > D * 0.3f) {
        float w = (along - D*0.3f) / D;
        if (w > 1.0f) w = 1.0f;
        cp -= 0.8f * w * w;
    }
    // v1.26.0: раскраска та же, что на CPU (pressureColorD повторяет
    // pressureColorInRange). До этого у ядра была своя зашитая шкала (cp+1)/2 и
    // свой набор цветов, поэтому при переключении CUDA/CPU модель меняла окраску,
    // а легенда в панели не соответствовала картинке.
    // v1.30.0: на CPU общий ограничитель aeroClampCp удалён — он резал ФИЗИЧЕСКИЙ
    // Cp перед расчётом сил, поэтому диапазон ограничивает только отображение
    // (здесь — pressureColorD по cpLo/cpHi, на CPU — glm::clamp внутри карты
    // цвета). Два нижних предела оставлены ровно как запас для картинки.
    if (cp > 2.0f) cp = 2.0f;
    if (cp < -4.0f) cp = -4.0f;
    outCol[i] = pressureColorD(cp, prm.cpLo, prm.cpHi, prm.colorMap);
}

// ============ Host API ============
// Сколько ячеек SDF реально лежит в g_dDist. Нужно, чтобы ядро не читало поле
// по размерам новой сетки, если загрузить старое/новое поле не удалось.
static long long g_dDistCount = 0;

extern "C" void setVoxelData(const int* voxel, const float* dist,
                             int nx, int ny, int nz,
                             float mnX, float mnY, float mnZ,
                             float csX, float csY, float csZ)
{
    (void)voxel; (void)mnX; (void)mnY; (void)mnZ; (void)csX; (void)csY; (void)csZ;
    long long total = (long long)nx * (long long)ny * (long long)nz;
    if (total <= 0 || !dist) {
        if (g_dDist) { cudaFree(g_dDist); g_dDist = nullptr; }
        g_dDistCount = 0;
        return;
    }
    // v1.26.0 — раньше ошибки cudaMalloc/cudaMemcpy не проверялись: при неудаче
    // g_dDist оставался освобождённым или мусорным, а ядра продолжали его
    // разыменовывать. Теперь новый буфер готовится отдельно и подменяет старый
    // только после успешной загрузки, а причина уходит в журнал.
    float* tmp = nullptr;
    cudaError_t e = cudaMalloc(&tmp, (size_t)total * sizeof(float));
    if (e != cudaSuccess) { cudaRecordErrorAt(e, __FILE__, __LINE__); return; }
    e = cudaMemcpy(tmp, dist, (size_t)total * sizeof(float), cudaMemcpyHostToDevice);
    if (e != cudaSuccess) { cudaRecordErrorAt(e, __FILE__, __LINE__); cudaFree(tmp); return; }
    if (g_dDist) cudaFree(g_dDist);
    g_dDist = tmp;
    g_dDistCount = total;
}

// Поле SDF обязано соответствовать текущей сетке из FlowParams, иначе ядро
// читало бы память за пределами буфера (сетка перестраивается на лету).
static void validateDistField(const FlowParams& prm) {
    if (!g_dDist) return;
    long long need = (long long)prm.gridNx * (long long)prm.gridNy * (long long)prm.gridNz;
    if (need <= 0 || need != g_dDistCount) {
        cudaFree(g_dDist);
        g_dDist = nullptr;
        g_dDistCount = 0;
    }
}

// =====================================================
// v1.26.0 — постоянные буферы устройства.
//
// Раньше каждый вызов (то есть каждый кадр) делал 2-3 cudaMalloc/cudaFree и
// cudaDeviceSynchronize после запуска ядра. Аллокации на устройстве дороги и
// фрагментируют память, а синхронизация дублировалась: cudaMemcpy D2H на потоке
// по умолчанию и так блокирующая. Теперь буферы живут между кадрами и растут с
// запасом, лишних синхронизаций нет, память освобождается один раз — при
// завершении (cudaReleaseAll).
// =====================================================
static float3* g_dPos   = nullptr; static size_t g_capPos   = 0;
// v1.34.0 — скорость частицы как состояние (раньше её не было вовсе).
static float3* g_dVel   = nullptr; static size_t g_capVel   = 0;
static int     g_velCount = 0;   // для скольких частиц скорость валидна
static float3* g_dCol   = nullptr; static size_t g_capCol   = 0;
static float3* g_dVerts = nullptr; static size_t g_capVerts = 0;
static float3* g_dNorms = nullptr; static size_t g_capNorms = 0;

static bool ensureBuffer(float3** pp, size_t* cap, size_t need) {
    if (!pp || !cap || need == 0) return false;
    if (*pp && *cap >= need) return true;
    size_t want = need + need / 4 + 1024;   // запас 25%, чтобы не расти каждый кадр
    float3* tmp = nullptr;
    cudaError_t e = cudaMalloc(&tmp, want * sizeof(float3));
    if (e != cudaSuccess) { cudaRecordErrorAt(e, __FILE__, __LINE__); return false; }
    if (*pp) cudaFree(*pp);
    *pp = tmp;
    *cap = want;
    return true;
}

extern "C" void cudaReleaseAll() {
    if (g_dPos)   { cudaFree(g_dPos);   g_dPos = nullptr;   g_capPos = 0; }
    if (g_dVel)   { cudaFree(g_dVel);   g_dVel = nullptr;   g_capVel = 0; g_velCount = 0; }
    if (g_dCol)   { cudaFree(g_dCol);   g_dCol = nullptr;   g_capCol = 0; }
    if (g_dVerts) { cudaFree(g_dVerts); g_dVerts = nullptr; g_capVerts = 0; }
    if (g_dNorms) { cudaFree(g_dNorms); g_dNorms = nullptr; g_capNorms = 0; }
    if (g_dDist)  { cudaFree(g_dDist);  g_dDist = nullptr;  g_dDistCount = 0; }
    cudaLbmShutdown();
}

// =====================================================
// CUDA D3Q19 LBM Kernels (v1.46.0)
// Pull-streaming + Half-way Bounce-Back + BGK/TRT + Smagorinsky LES + Sponge
// =====================================================
__constant__ int d_lbmCx[19] = {
    0,  1,-1, 0, 0, 0, 0,  1,-1, 1,-1,  1,-1, 1,-1,  0, 0, 0, 0
};
__constant__ int d_lbmCy[19] = {
    0,  0, 0, 1,-1, 0, 0,  1,-1,-1, 1,  0, 0, 0, 0,  1,-1, 1,-1
};
__constant__ int d_lbmCz[19] = {
    0,  0, 0, 0, 0, 1,-1,  0, 0, 0, 0,  1,-1,-1, 1,  1,-1,-1, 1
};
__constant__ int d_lbmOpp[19] = {
    0, 2,1,4,3,6,5, 8,7,10,9, 12,11,14,13, 16,15,18,17
};
__constant__ float d_lbmW[19] = {
    1.0f/3.0f,
    1.0f/18.0f, 1.0f/18.0f, 1.0f/18.0f, 1.0f/18.0f, 1.0f/18.0f, 1.0f/18.0f,
    1.0f/36.0f, 1.0f/36.0f, 1.0f/36.0f, 1.0f/36.0f,
    1.0f/36.0f, 1.0f/36.0f, 1.0f/36.0f, 1.0f/36.0f,
    1.0f/36.0f, 1.0f/36.0f, 1.0f/36.0f, 1.0f/36.0f
};

static float*         g_dLbmF0    = nullptr;
static float*         g_dLbmF1    = nullptr;
static unsigned char* g_dLbmSolid = nullptr;
static float*         g_dLbmRho   = nullptr;
static float*         g_dLbmUx    = nullptr;
static float*         g_dLbmUy    = nullptr;
static float*         g_dLbmUz    = nullptr;
static float*         g_hPinRho   = nullptr;
static float*         g_hPinUx    = nullptr;
static float*         g_hPinUy    = nullptr;
static float*         g_hPinUz    = nullptr;
static size_t         g_dLbmCells = 0;
static float3*        g_dPartPos  = nullptr;
static size_t         g_capPartPos = 0;

__device__ __forceinline__ float lbmFeqDev(int q, float rho, float ux, float uy, float uz, float usqr) {
    const float cu = (float)d_lbmCx[q] * ux + (float)d_lbmCy[q] * uy + (float)d_lbmCz[q] * uz;
    return d_lbmW[q] * rho * (1.0f + 3.0f * cu + 4.5f * cu * cu - 1.5f * usqr);
}

__global__ void lbmD3Q19StepKernel(const float* __restrict__ fSrc,
                                   float* __restrict__ fDst,
                                   const unsigned char* __restrict__ solid,
                                   float* __restrict__ outRho,
                                   float* __restrict__ outUx,
                                   float* __restrict__ outUy,
                                   float* __restrict__ outUz,
                                   int nx, int ny, int nz,
                                   float tau, float smagC,
                                   float inUx, float inUy, float inUz,
                                   int flowAxis, int flowSign,
                                   int spongeLayers, float spongeStrength,
                                   int collisionMode, int writeMacro)
{
    const int x = (int)(blockIdx.x * blockDim.x + threadIdx.x);
    const int y = (int)(blockIdx.y * blockDim.y + threadIdx.y);
    const int z = (int)(blockIdx.z * blockDim.z + threadIdx.z);
    if (x >= nx || y >= ny || z >= nz) return;
    const size_t total = (size_t)nx * (size_t)ny * (size_t)nz;
    const int idx = (z * ny + y) * nx + x;

    if (solid[idx]) {
        if (writeMacro) {
            outRho[idx] = 1.0f;
            outUx[idx] = 0.0f; outUy[idx] = 0.0f; outUz[idx] = 0.0f;
        }
        return;
    }

    // Pull-streaming + half-way bounce-back on solid neighbors + domain edges
    float fi[19];
    for (int q = 0; q < 19; ++q) {
        const int sx = x - d_lbmCx[q];
        const int sy = y - d_lbmCy[q];
        const int sz = z - d_lbmCz[q];
        if (sx < 0 || sx >= nx || sy < 0 || sy >= ny || sz < 0 || sz >= nz) {
            // Domain boundary: free-slip/zero-gradient pull from current cell or opp
            fi[q] = fSrc[(size_t)q * total + idx];
        } else {
            const size_t sIdx = ((size_t)sz * (size_t)ny + (size_t)sy) * (size_t)nx + (size_t)sx;
            if (solid[sIdx]) {
                fi[q] = fSrc[(size_t)d_lbmOpp[q] * total + idx];
            } else {
                fi[q] = fSrc[(size_t)q * total + sIdx];
            }
        }
    }

    // Boundary conditions on inlet / outlet faces along flowAxis
    const int coord = (flowAxis == 0) ? x : ((flowAxis == 1) ? y : z);
    const int maxC  = (flowAxis == 0) ? nx : ((flowAxis == 1) ? ny : nz);
    const bool isInlet  = (flowSign > 0) ? (coord == 0) : (coord == maxC - 1);
    const bool isOutlet = (flowSign > 0) ? (coord == maxC - 1) : (coord == 0);

    if (isInlet) {
        const float usqr = inUx * inUx + inUy * inUy + inUz * inUz;
        for (int q = 0; q < 19; ++q) {
            const float feq = lbmFeqDev(q, 1.0f, inUx, inUy, inUz, usqr);
            fi[q] = feq;
            fDst[(size_t)q * total + idx] = feq;
        }
        if (writeMacro) {
            outRho[idx] = 1.0f;
            outUx[idx] = inUx; outUy[idx] = inUy; outUz[idx] = inUz;
        }
        return;
    }

    float rho = 0.0f, ux = 0.0f, uy = 0.0f, uz = 0.0f;
    for (int q = 0; q < 19; ++q) {
        const float v = fi[q];
        rho += v;
        ux  += v * (float)d_lbmCx[q];
        uy  += v * (float)d_lbmCy[q];
        uz  += v * (float)d_lbmCz[q];
    }
    if (!(rho > 0.5f && rho < 1.5f)) {
        rho = 1.0f; ux = inUx; uy = inUy; uz = inUz;
    } else {
        const float invR = 1.0f / rho;
        ux *= invR; uy *= invR; uz *= invR;
    }

    // Clamp velocity for Ma_LB stability (< 0.3), also catches NaN/Inf via negated comparison
    float usqr = ux * ux + uy * uy + uz * uz;
    if (!(usqr >= 0.0f && usqr <= 0.09f)) {
        const float sc = (usqr > 1e-12f && usqr < 1e20f) ? (0.3f / sqrtf(usqr)) : 0.0f;
        ux *= sc; uy *= sc; uz *= sc;
        usqr = ux * ux + uy * uy + uz * uz;
    }

    // Smagorinsky LES effective relaxation time
    float tauEff = tau;
    if (smagC > 0.0f) {
        float Pxx = 0.0f, Pyy = 0.0f, Pzz = 0.0f, Pxy = 0.0f, Pxz = 0.0f, Pyz = 0.0f;
        for (int q = 0; q < 19; ++q) {
            const float fneq = fi[q] - lbmFeqDev(q, rho, ux, uy, uz, usqr);
            const float cx = (float)d_lbmCx[q], cy = (float)d_lbmCy[q], cz = (float)d_lbmCz[q];
            Pxx += cx * cx * fneq; Pyy += cy * cy * fneq; Pzz += cz * cz * fneq;
            Pxy += cx * cy * fneq; Pxz += cx * cz * fneq; Pyz += cy * cz * fneq;
        }
        const float Qmag = sqrtf(2.0f * (Pxx*Pxx + Pyy*Pyy + Pzz*Pzz + 2.0f*(Pxy*Pxy + Pxz*Pxz + Pyz*Pyz)));
        const float Cs2 = smagC * smagC;
        tauEff = 0.5f * (tau + sqrtf(tau * tau + 18.0f * Cs2 * Qmag / rho));
        if (tauEff < 0.502f) tauEff = 0.502f;
        if (tauEff > 5.0f)   tauEff = 5.0f;
    }

    // Outlet sponge damping layer
    if (spongeLayers > 0 && spongeStrength > 0.0f) {
        const int distFromOut = (flowSign > 0) ? (maxC - 1 - coord) : coord;
        if (distFromOut < spongeLayers) {
            const float s = 1.0f - (float)distFromOut / (float)spongeLayers;
            tauEff = tauEff + spongeStrength * s * s * 0.5f;
        }
    }

    const float omegaPlus = 1.0f / tauEff;
    // TRT magic Lambda = 3/16 -> omegaMinus
    const float omegaMinus = (collisionMode == 1)
        ? (1.0f / (0.5f + (3.0f / 16.0f) / fmaxf(1e-4f, tauEff - 0.5f)))
        : omegaPlus;

    float feqArr[19];
    for (int q = 0; q < 19; ++q) {
        feqArr[q] = lbmFeqDev(q, rho, ux, uy, uz, usqr);
    }

    if (collisionMode == 1) {
        for (int q = 0; q < 19; ++q) {
            const int qo = d_lbmOpp[q];
            const float fPlus  = 0.5f * (fi[q] + fi[qo]);
            const float fMinus = 0.5f * (fi[q] - fi[qo]);
            const float feqPlus  = 0.5f * (feqArr[q] + feqArr[qo]);
            const float feqMinus = 0.5f * (feqArr[q] - feqArr[qo]);
            float fn = fi[q] - omegaPlus * (fPlus - feqPlus) - omegaMinus * (fMinus - feqMinus);
            if (isOutlet) fn = 0.5f * fn + 0.5f * lbmFeqDev(q, 1.0f, ux, uy, uz, usqr);
            fDst[(size_t)q * total + idx] = fn;
        }
    } else {
        for (int q = 0; q < 19; ++q) {
            float fn = fi[q] - omegaPlus * (fi[q] - feqArr[q]);
            if (isOutlet) fn = 0.5f * fn + 0.5f * lbmFeqDev(q, 1.0f, ux, uy, uz, usqr);
            fDst[(size_t)q * total + idx] = fn;
        }
    }

    if (writeMacro) {
        outRho[idx] = rho;
        outUx[idx] = ux; outUy[idx] = uy; outUz[idx] = uz;
    }
}

extern "C" void cudaLbmShutdown() {
    if (g_hPinRho)   { cudaFreeHost(g_hPinRho);   g_hPinRho = nullptr; }
    if (g_hPinUx)    { cudaFreeHost(g_hPinUx);    g_hPinUx = nullptr; }
    if (g_hPinUy)    { cudaFreeHost(g_hPinUy);    g_hPinUy = nullptr; }
    if (g_hPinUz)    { cudaFreeHost(g_hPinUz);    g_hPinUz = nullptr; }
    if (g_dLbmF0)    { cudaFree(g_dLbmF0);    g_dLbmF0 = nullptr; }
    if (g_dLbmF1)    { cudaFree(g_dLbmF1);    g_dLbmF1 = nullptr; }
    if (g_dLbmSolid) { cudaFree(g_dLbmSolid); g_dLbmSolid = nullptr; }
    if (g_dLbmRho)   { cudaFree(g_dLbmRho);   g_dLbmRho = nullptr; }
    if (g_dLbmUx)    { cudaFree(g_dLbmUx);    g_dLbmUx = nullptr; }
    if (g_dLbmUy)    { cudaFree(g_dLbmUy);    g_dLbmUy = nullptr; }
    if (g_dLbmUz)    { cudaFree(g_dLbmUz);    g_dLbmUz = nullptr; }
    if (g_dPartPos)  { cudaFree(g_dPartPos);  g_dPartPos = nullptr; g_capPartPos = 0; }
    g_dLbmCells = 0;
}

extern "C" int cudaLbmAvailable() {
    static int cached = -1;
    if (cached >= 0) return cached;
    CudaBackendInfo info;
    cudaProbeBackend(&info);
    cached = info.usable ? 1 : 0;
    return cached;
}

extern "C" int cudaLbmInit(const unsigned char* solidMask, const float* fInit, const CudaLbmConfig* cfg) {
    if (!solidMask || !fInit || !cfg) return 0;
    const size_t total = (size_t)cfg->nx * (size_t)cfg->ny * (size_t)cfg->nz;
    if (total == 0) return 0;
    if (!cudaLbmAvailable()) return 0;

    cudaLbmShutdown();
    auto fail = [&](cudaError_t e, const char* file, int line) -> int {
        cudaRecordErrorAt(e, file, line);
        cudaLbmShutdown();
        return 0;
    };

    cudaError_t e;
    if ((e = cudaMalloc(&g_dLbmF0,    19 * total * sizeof(float))) != cudaSuccess) return fail(e, __FILE__, __LINE__);
    if ((e = cudaMalloc(&g_dLbmF1,    19 * total * sizeof(float))) != cudaSuccess) return fail(e, __FILE__, __LINE__);
    if ((e = cudaMalloc(&g_dLbmSolid, total * sizeof(unsigned char))) != cudaSuccess) return fail(e, __FILE__, __LINE__);
    if ((e = cudaMalloc(&g_dLbmRho,   total * sizeof(float))) != cudaSuccess) return fail(e, __FILE__, __LINE__);
    if ((e = cudaMalloc(&g_dLbmUx,    total * sizeof(float))) != cudaSuccess) return fail(e, __FILE__, __LINE__);
    if ((e = cudaMalloc(&g_dLbmUy,    total * sizeof(float))) != cudaSuccess) return fail(e, __FILE__, __LINE__);
    if ((e = cudaMalloc(&g_dLbmUz,    total * sizeof(float))) != cudaSuccess) return fail(e, __FILE__, __LINE__);

    // Optional pinned host buffers for faster PCIe DeviceToHost transfers
    if (cudaHostAlloc(&g_hPinRho, total * sizeof(float), cudaHostAllocDefault) != cudaSuccess ||
        cudaHostAlloc(&g_hPinUx,  total * sizeof(float), cudaHostAllocDefault) != cudaSuccess ||
        cudaHostAlloc(&g_hPinUy,  total * sizeof(float), cudaHostAllocDefault) != cudaSuccess ||
        cudaHostAlloc(&g_hPinUz,  total * sizeof(float), cudaHostAllocDefault) != cudaSuccess) {
        if (g_hPinRho) { cudaFreeHost(g_hPinRho); g_hPinRho = nullptr; }
        if (g_hPinUx)  { cudaFreeHost(g_hPinUx);  g_hPinUx = nullptr; }
        if (g_hPinUy)  { cudaFreeHost(g_hPinUy);  g_hPinUy = nullptr; }
        if (g_hPinUz)  { cudaFreeHost(g_hPinUz);  g_hPinUz = nullptr; }
        cudaGetLastError(); // clear non-fatal pinned allocation status
    }

    if ((e = cudaMemcpy(g_dLbmF0, fInit, 19 * total * sizeof(float), cudaMemcpyHostToDevice)) != cudaSuccess)
        return fail(e, __FILE__, __LINE__);
    if ((e = cudaMemcpy(g_dLbmSolid, solidMask, total * sizeof(unsigned char), cudaMemcpyHostToDevice)) != cudaSuccess)
        return fail(e, __FILE__, __LINE__);
    g_dLbmCells = total;
    return 1;
}

extern "C" int cudaLbmStep(int steps, const CudaLbmConfig* cfg,
                           float* outRho, float* outUx, float* outUy, float* outUz) {
    if (!cfg || steps <= 0 || g_dLbmCells == 0 || !g_dLbmF0 || !g_dLbmF1) return 0;
    const size_t total = (size_t)cfg->nx * (size_t)cfg->ny * (size_t)cfg->nz;
    if (total != g_dLbmCells) return 0;

    const dim3 block(8, 8, 4);
    const dim3 grid((unsigned int)((cfg->nx + 7) / 8),
                    (unsigned int)((cfg->ny + 7) / 8),
                    (unsigned int)((cfg->nz + 3) / 4));
    for (int s = 0; s < steps; ++s) {
        // Always refresh resident GPU macroscopic velocity fields on the final step of a batch
        // so GPU particle advection can sample g_dLbmUx/Uy/Uz with zero host-device copies.
        const int writeMacro = (s == steps - 1) ? 1 : 0;
        lbmD3Q19StepKernel<<<grid, block>>>(
            g_dLbmF0, g_dLbmF1, g_dLbmSolid,
            g_dLbmRho, g_dLbmUx, g_dLbmUy, g_dLbmUz,
            cfg->nx, cfg->ny, cfg->nz,
            cfg->tau, cfg->smagorinskyC,
            cfg->inUx, cfg->inUy, cfg->inUz,
            cfg->flowAxis, cfg->flowSign,
            cfg->spongeLayers, cfg->spongeStrength,
            cfg->collisionMode, writeMacro);
        cudaError_t e = cudaGetLastError();
        if (e != cudaSuccess) {
            cudaRecordErrorAt(e, __FILE__, __LINE__);
            cudaLbmShutdown();
            return 0;
        }
        float* tmp = g_dLbmF0; g_dLbmF0 = g_dLbmF1; g_dLbmF1 = tmp;
    }

    if (outRho && outUx && outUy && outUz) {
        cudaError_t e;
        if (g_hPinRho && g_hPinUx && g_hPinUy && g_hPinUz) {
            if ((e = cudaMemcpy(g_hPinRho, g_dLbmRho, total * sizeof(float), cudaMemcpyDeviceToHost)) != cudaSuccess ||
                (e = cudaMemcpy(g_hPinUx,  g_dLbmUx,  total * sizeof(float), cudaMemcpyDeviceToHost)) != cudaSuccess ||
                (e = cudaMemcpy(g_hPinUy,  g_dLbmUy,  total * sizeof(float), cudaMemcpyDeviceToHost)) != cudaSuccess ||
                (e = cudaMemcpy(g_hPinUz,  g_dLbmUz,  total * sizeof(float), cudaMemcpyDeviceToHost)) != cudaSuccess) {
                cudaRecordErrorAt(e, __FILE__, __LINE__);
                cudaLbmShutdown();
                return 0;
            }
            std::memcpy(outRho, g_hPinRho, total * sizeof(float));
            std::memcpy(outUx,  g_hPinUx,  total * sizeof(float));
            std::memcpy(outUy,  g_hPinUy,  total * sizeof(float));
            std::memcpy(outUz,  g_hPinUz,  total * sizeof(float));
        } else if ((e = cudaMemcpy(outRho, g_dLbmRho, total * sizeof(float), cudaMemcpyDeviceToHost)) != cudaSuccess ||
                   (e = cudaMemcpy(outUx,  g_dLbmUx,  total * sizeof(float), cudaMemcpyDeviceToHost)) != cudaSuccess ||
                   (e = cudaMemcpy(outUy,  g_dLbmUy,  total * sizeof(float), cudaMemcpyDeviceToHost)) != cudaSuccess ||
                   (e = cudaMemcpy(outUz,  g_dLbmUz,  total * sizeof(float), cudaMemcpyDeviceToHost)) != cudaSuccess) {
            cudaRecordErrorAt(e, __FILE__, __LINE__);
            cudaLbmShutdown();
            return 0;
        }
    }
    return 1;
}

__device__ __forceinline__ float3 sampleLbmVelDev(float3 p,
                                                  const float* __restrict__ dUx,
                                                  const float* __restrict__ dUy,
                                                  const float* __restrict__ dUz,
                                                  CudaLbmVelocityGrid g)
{
    const float3 freeU = make_float3(g.freeUx, g.freeUy, g.freeUz);
    if (!dUx || !dUy || !dUz || g.nx < 2 || g.ny < 2 || g.nz < 2 || g.cellSize <= 0.0f) return freeU;

    const float invCs = 1.0f / g.cellSize;
    const float fx = (p.x - g.minX) * invCs - 0.5f;
    const float fy = (p.y - g.minY) * invCs - 0.5f;
    const float fz = (p.z - g.minZ) * invCs - 0.5f;
    if (fx < 0.0f || fy < 0.0f || fz < 0.0f ||
        fx >= (float)(g.nx - 1) || fy >= (float)(g.ny - 1) || fz >= (float)(g.nz - 1)) {
        return freeU;
    }

    const int ix = (int)floorf(fx);
    const int iy = (int)floorf(fy);
    const int iz = (int)floorf(fz);
    const float tx = fx - (float)ix;
    const float ty = fy - (float)iy;
    const float tz = fz - (float)iz;

    const size_t nxy = (size_t)g.nx * (size_t)g.ny;
    const size_t i000 = (size_t)iz * nxy + (size_t)iy * (size_t)g.nx + (size_t)ix;
    const size_t i100 = i000 + 1;
    const size_t i010 = i000 + (size_t)g.nx;
    const size_t i110 = i010 + 1;
    const size_t i001 = i000 + nxy;
    const size_t i101 = i001 + 1;
    const size_t i011 = i001 + (size_t)g.nx;
    const size_t i111 = i011 + 1;

    auto trilerp = [&](const float* __restrict__ fld) -> float {
        const float c00 = fld[i000] * (1.0f - tx) + fld[i100] * tx;
        const float c10 = fld[i010] * (1.0f - tx) + fld[i110] * tx;
        const float c01 = fld[i001] * (1.0f - tx) + fld[i101] * tx;
        const float c11 = fld[i011] * (1.0f - tx) + fld[i111] * tx;
        const float c0  = c00 * (1.0f - ty) + c10 * ty;
        const float c1  = c01 * (1.0f - ty) + c11 * ty;
        return c0 * (1.0f - tz) + c1 * tz;
    };

    const float vx = trilerp(dUx) * g.velScale;
    const float vy = trilerp(dUy) * g.velScale;
    const float vz = trilerp(dUz) * g.velScale;
    if (!isfinite(vx) || !isfinite(vy) || !isfinite(vz)) return freeU;
    return make_float3(vx, vy, vz);
}

__global__ void updateParticlesLbmKernel(float3* __restrict__ pos,
                                         int count, float dtSub, int substeps,
                                         const float* __restrict__ dUx,
                                         const float* __restrict__ dUy,
                                         const float* __restrict__ dUz,
                                         CudaLbmVelocityGrid g)
{
    const int idx = (int)(blockIdx.x * blockDim.x + threadIdx.x);
    if (idx >= count) return;
    float3 p = pos[idx];
    for (int s = 0; s < substeps; ++s) {
        const float3 k1 = sampleLbmVelDev(p, dUx, dUy, dUz, g);
        const float3 p2 = make_float3(p.x + 0.5f * dtSub * k1.x, p.y + 0.5f * dtSub * k1.y, p.z + 0.5f * dtSub * k1.z);
        const float3 k2 = sampleLbmVelDev(p2, dUx, dUy, dUz, g);
        const float3 p3 = make_float3(p.x + 0.5f * dtSub * k2.x, p.y + 0.5f * dtSub * k2.y, p.z + 0.5f * dtSub * k2.z);
        const float3 k3 = sampleLbmVelDev(p3, dUx, dUy, dUz, g);
        const float3 p4 = make_float3(p.x + dtSub * k3.x, p.y + dtSub * k3.y, p.z + dtSub * k3.z);
        const float3 k4 = sampleLbmVelDev(p4, dUx, dUy, dUz, g);
        const float inv6 = dtSub / 6.0f;
        p.x += inv6 * (k1.x + 2.0f * k2.x + 2.0f * k3.x + k4.x);
        p.y += inv6 * (k1.y + 2.0f * k2.y + 2.0f * k3.y + k4.y);
        p.z += inv6 * (k1.z + 2.0f * k2.z + 2.0f * k3.z + k4.z);
    }
    pos[idx] = p;
}

extern "C" int cudaUpdateParticlesLBM(float* hPosXYZ, int count, float dt, int substeps,
                                      const CudaLbmVelocityGrid* grid, int uploadFromHost, int downloadToHost)
{
    if (count <= 0 || !grid || dt <= 0.0f || g_dLbmCells == 0 || !g_dLbmUx || !g_dLbmUy || !g_dLbmUz) {
        return 0;
    }
    const size_t total = (size_t)grid->nx * (size_t)grid->ny * (size_t)grid->nz;
    if (total != g_dLbmCells) return 0;

    if (!ensureBuffer(&g_dPartPos, &g_capPartPos, (size_t)count)) return 0;
    cudaError_t e;
    if (uploadFromHost) {
        if (!hPosXYZ) return 0;
        e = cudaMemcpy(g_dPartPos, hPosXYZ, (size_t)count * sizeof(float3), cudaMemcpyHostToDevice);
        if (e != cudaSuccess) { cudaRecordErrorAt(e, __FILE__, __LINE__); return 0; }
    }

    int clampedSub = (substeps < 1) ? 1 : (substeps > 8 ? 8 : substeps);
    const float dtSub = dt / (float)clampedSub;
    const int bs = 256;
    const int nb = (count + bs - 1) / bs;
    updateParticlesLbmKernel<<<nb, bs>>>(g_dPartPos, count, dtSub, clampedSub,
                                         g_dLbmUx, g_dLbmUy, g_dLbmUz, *grid);
    e = cudaGetLastError();
    if (e != cudaSuccess) {
        cudaRecordErrorAt(e, __FILE__, __LINE__);
        return 0;
    }

    if (downloadToHost) {
        if (!hPosXYZ) return 0;
        e = cudaMemcpy(hPosXYZ, g_dPartPos, (size_t)count * sizeof(float3), cudaMemcpyDeviceToHost);
        if (e != cudaSuccess) {
            cudaRecordErrorAt(e, __FILE__, __LINE__);
            return 0;
        }
    }
    return 1;
}



extern "C" void computeVertexPressureCUDA(const std::vector<float>& verts,
                                           const std::vector<float>& nrms,
                                           std::vector<float>& outCol,
                                           int n, const FlowParams& prm)
{
    if (n <= 0) return;
    if ((int)verts.size() < n * 3 || (int)nrms.size() < n * 3) return;
    try { outCol.resize((size_t)n * 3); } catch (...) { return; }
    if (!ensureBuffer(&g_dVerts, &g_capVerts, (size_t)n)) return;
    if (!ensureBuffer(&g_dNorms, &g_capNorms, (size_t)n)) return;
    if (!ensureBuffer(&g_dCol,   &g_capCol,   (size_t)n)) return;
    validateDistField(prm);
    CUDA_CHECK(cudaMemcpy(g_dVerts, verts.data(), (size_t)n * 3 * sizeof(float), cudaMemcpyHostToDevice));
    CUDA_CHECK(cudaMemcpy(g_dNorms, nrms.data(),  (size_t)n * 3 * sizeof(float), cudaMemcpyHostToDevice));
    int bs = 256, nb = (n + bs - 1) / bs;
    pressureKernel<<<nb, bs>>>(g_dVerts, g_dNorms, g_dCol, n, prm, g_dDist);
    CUDA_CHECK(cudaGetLastError());
    CUDA_CHECK(cudaMemcpy(outCol.data(), g_dCol, (size_t)n * 3 * sizeof(float), cudaMemcpyDeviceToHost));
}