#include <cuda_runtime.h>
#include <cuda_fp16.h>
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
static int   g_voxNx = 0, g_voxNy = 0, g_voxNz = 0;
static float g_voxMinX = 0.0f, g_voxMinY = 0.0f, g_voxMinZ = 0.0f;
static float g_voxCsX = 1.0f, g_voxCsY = 1.0f, g_voxCsZ = 1.0f;

extern "C" void setVoxelData(const int* voxel, const float* dist,
                             int nx, int ny, int nz,
                             float mnX, float mnY, float mnZ,
                             float csX, float csY, float csZ)
{
    (void)voxel;
    long long total = (long long)nx * (long long)ny * (long long)nz;
    if (total <= 0 || !dist) {
        if (g_dDist) { cudaFree(g_dDist); g_dDist = nullptr; }
        g_dDistCount = 0;
        g_voxNx = g_voxNy = g_voxNz = 0;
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
    g_voxNx = nx; g_voxNy = ny; g_voxNz = nz;
    g_voxMinX = mnX; g_voxMinY = mnY; g_voxMinZ = mnZ;
    g_voxCsX = (csX > 1e-8f) ? csX : 1.0f;
    g_voxCsY = (csY > 1e-8f) ? csY : g_voxCsX;
    g_voxCsZ = (csZ > 1e-8f) ? csZ : g_voxCsX;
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
__constant__ int d_lbmReflX[19] = {
    0, 2,1, 3,4, 5,6, 10,9,8,7, 14,13,12,11, 15,16,17,18
};
__constant__ int d_lbmReflY[19] = {
    0, 1,2, 4,3, 5,6, 9,10,7,8, 11,12,13,14, 18,17,16,15
};
__constant__ int d_lbmReflZ[19] = {
    0, 1,2, 3,4, 6,5, 7,8,9,10, 13,14,11,12, 17,18,15,16
};
__constant__ float d_lbmMrtInvD[19] = {
    1.0f/19.0f, 1.0f/2394.0f, 1.0f/252.0f,
    1.0f/10.0f, 1.0f/40.0f, 1.0f/10.0f, 1.0f/40.0f, 1.0f/10.0f, 1.0f/40.0f,
    1.0f/36.0f, 1.0f/72.0f, 1.0f/12.0f, 1.0f/24.0f,
    1.0f/4.0f, 1.0f/4.0f, 1.0f/4.0f,
    1.0f/8.0f, 1.0f/8.0f, 1.0f/8.0f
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
static __half*        g_dLbmG0    = nullptr;
static __half*        g_dLbmG1    = nullptr;
static int            g_dLbmUseFp16 = 0;
static unsigned char* g_dLbmSolid = nullptr;
static float*         g_dLbmSDF   = nullptr;
static float*         g_dLbmRho   = nullptr;
static float*         g_dLbmUx    = nullptr;
static float*         g_dLbmUy    = nullptr;
static float*         g_dLbmUz    = nullptr;
static float*         g_dSnapRho  = nullptr;
static float*         g_dSnapUx   = nullptr;
static float*         g_dSnapUy   = nullptr;
static float*         g_dSnapUz   = nullptr;
static float*         g_hPinRho   = nullptr;
static float*         g_hPinUx    = nullptr;
static float*         g_hPinUy    = nullptr;
static float*         g_hPinUz    = nullptr;
static double*        g_dMemAccum = nullptr;
static double*        g_hPinMem   = nullptr;
static cudaStream_t   g_streamCompute = nullptr;
static cudaStream_t   g_streamCopy    = nullptr;
static cudaEvent_t    g_evStepDone    = nullptr;
static cudaEvent_t    g_evCopyDone    = nullptr;
static int            g_copyInFlight  = 0;
static size_t         g_dLbmCells = 0;
static float3*        g_dPartPos  = nullptr;
static size_t         g_capPartPos = 0;

struct LbmMat4Dev { float m[16]; };

__device__ __forceinline__ float lbmReadPop(const float* __restrict__ p, size_t off, int) {
    return p[off];
}
__device__ __forceinline__ float lbmReadPop(const __half* __restrict__ p, size_t off, int q) {
    return __half2float(p[off]) + d_lbmW[q];
}
__device__ __forceinline__ void lbmWritePop(float* __restrict__ p, size_t off, int, float v) {
    p[off] = v;
}
__device__ __forceinline__ void lbmWritePop(__half* __restrict__ p, size_t off, int q, float v) {
    p[off] = __float2half(v - d_lbmW[q]);
}

__device__ __forceinline__ void atomicAddDoubleDev(double* addr, double val) {
#if defined(__CUDA_ARCH__) && (__CUDA_ARCH__ >= 600)
    atomicAdd(addr, val);
#else
    unsigned long long* addrUll = (unsigned long long*)addr;
    unsigned long long old = *addrUll, assumed;
    do {
        assumed = old;
        old = atomicCAS(addrUll, assumed, __double_as_longlong(val + __longlong_as_double(assumed)));
    } while (assumed != old);
#endif
}

__device__ __forceinline__ float lbmFeqDev(int q, float rho, float ux, float uy, float uz, float usqr) {
    const float cu = (float)d_lbmCx[q] * ux + (float)d_lbmCy[q] * uy + (float)d_lbmCz[q] * uz;
    return d_lbmW[q] * rho * (1.0f + 3.0f * cu + 4.5f * cu * cu - 1.5f * usqr);
}

__global__ void lbmF32ToG16Kernel(const float* __restrict__ src, __half* __restrict__ dst,
                                  size_t n, float wq) {
    const size_t i = (size_t)blockIdx.x * (size_t)blockDim.x + (size_t)threadIdx.x;
    if (i < n) dst[i] = __float2half(src[i] - wq);
}

__device__ __forceinline__ float sampleVoxSdfTrilerpDev(float3 pLoc, const float* __restrict__ dist,
                                                        int vnx, int vny, int vnz,
                                                        float mnX, float mnY, float mnZ,
                                                        float csX, float csY, float csZ)
{
    const float maxX = mnX + csX * (float)vnx;
    const float maxY = mnY + csY * (float)vny;
    const float maxZ = mnZ + csZ * (float)vnz;
    if (pLoc.x < mnX || pLoc.x > maxX || pLoc.y < mnY || pLoc.y > maxY || pLoc.z < mnZ || pLoc.z > maxZ) {
        return 1e6f;
    }
    const float fx = (pLoc.x - mnX) / csX - 0.5f;
    const float fy = (pLoc.y - mnY) / csY - 0.5f;
    const float fz = (pLoc.z - mnZ) / csZ - 0.5f;
    const int ix0 = (int)floorf(fx), iy0 = (int)floorf(fy), iz0 = (int)floorf(fz);
    const int ix1 = ix0 + 1, iy1 = iy0 + 1, iz1 = iz0 + 1;
    if (ix0 >= 0 && iy0 >= 0 && iz0 >= 0 && ix1 < vnx && iy1 < vny && iz1 < vnz) {
        const float tx = fx - (float)ix0, ty = fy - (float)iy0, tz = fz - (float)iz0;
        const size_t nxy = (size_t)vnx * (size_t)vny;
        const size_t base = (size_t)iz0 * nxy + (size_t)iy0 * (size_t)vnx + (size_t)ix0;
        const float c00 = dist[base] * (1.0f - tx) + dist[base + 1] * tx;
        const float c10 = dist[base + vnx] * (1.0f - tx) + dist[base + vnx + 1] * tx;
        const float c01 = dist[base + nxy] * (1.0f - tx) + dist[base + nxy + 1] * tx;
        const float c11 = dist[base + nxy + vnx] * (1.0f - tx) + dist[base + nxy + vnx + 1] * tx;
        const float d = (c00 * (1.0f - ty) + c10 * ty) * (1.0f - tz) + (c01 * (1.0f - ty) + c11 * ty) * tz;
        return isfinite(d) ? d : 1e6f;
    }
    int gx = (int)floorf((pLoc.x - mnX) / csX);
    int gy = (int)floorf((pLoc.y - mnY) / csY);
    int gz = (int)floorf((pLoc.z - mnZ) / csZ);
    if (gx < 0) gx = 0; if (gx >= vnx) gx = vnx - 1;
    if (gy < 0) gy = 0; if (gy >= vny) gy = vny - 1;
    if (gz < 0) gz = 0; if (gz >= vnz) gz = vnz - 1;
    const float d = dist[((size_t)gz * (size_t)vny + (size_t)gy) * (size_t)vnx + (size_t)gx];
    return isfinite(d) ? d : 1e6f;
}

template <typename PopT>
__global__ void lbmMovingBodyKernel(PopT* __restrict__ fPop,
                                    unsigned char* __restrict__ solid,
                                    float* __restrict__ dSDF,
                                    const float* __restrict__ voxDist,
                                    int nx, int ny, int nz,
                                    int vnx, int vny, int vnz,
                                    float vMinX, float vMinY, float vMinZ,
                                    float vCsX, float vCsY, float vCsZ,
                                    float dMinX, float dMinY, float dMinZ,
                                    float dCsX, float dCsY, float dCsZ,
                                    LbmMat4Dev invM,
                                    float3 comCell, float3 linVelLB, float3 angVelLB)
{
    const int x = (int)(blockIdx.x * blockDim.x + threadIdx.x);
    const int y = (int)(blockIdx.y * blockDim.y + threadIdx.y);
    const int z = (int)(blockIdx.z * blockDim.z + threadIdx.z);
    if (x >= nx || y >= ny || z >= nz) return;
    const size_t total = (size_t)nx * (size_t)ny * (size_t)nz;
    const size_t idx = ((size_t)z * (size_t)ny + (size_t)y) * (size_t)nx + (size_t)x;

    const unsigned char prev = solid[idx];
    if (prev & 2u) {
        if (dSDF) dSDF[idx] = -0.5f;
        return;
    }

    const float px = dMinX + ((float)x + 0.5f) * dCsX;
    const float py = dMinY + ((float)y + 0.5f) * dCsY;
    const float pz = dMinZ + ((float)z + 0.5f) * dCsZ;
    // Column-major 4x4 transform invM * (px, py, pz, 1)
    const float lx = invM.m[0]*px + invM.m[4]*py + invM.m[8]*pz  + invM.m[12];
    const float ly = invM.m[1]*px + invM.m[5]*py + invM.m[9]*pz  + invM.m[13];
    const float lz = invM.m[2]*px + invM.m[6]*py + invM.m[10]*pz + invM.m[14];
    const float dWorld = sampleVoxSdfTrilerpDev(make_float3(lx, ly, lz), voxDist,
                                                vnx, vny, vnz, vMinX, vMinY, vMinZ, vCsX, vCsY, vCsZ);
    if (dSDF) dSDF[idx] = dWorld;

    const unsigned char nowBody = (dWorld <= 0.0f) ? 1u : 0u;
    solid[idx] = nowBody;

    // Newly exposed fluid cell: refill with feq(1.0, uWall)
    if ((prev & 1u) && !nowBody) {
        const float rx = ((float)x + 0.5f) - comCell.x;
        const float ry = ((float)y + 0.5f) - comCell.y;
        const float rz = ((float)z + 0.5f) - comCell.z;
        float uwx = linVelLB.x + (angVelLB.y * rz - angVelLB.z * ry);
        float uwy = linVelLB.y + (angVelLB.z * rx - angVelLB.x * rz);
        float uwz = linVelLB.z + (angVelLB.x * ry - angVelLB.y * rx);
        float usqr = uwx*uwx + uwy*uwy + uwz*uwz;
        if (usqr > 0.0625f) {
            const float sc = 0.25f / sqrtf(usqr);
            uwx *= sc; uwy *= sc; uwz *= sc;
            usqr = 0.0625f;
        }
        for (int q = 0; q < 19; ++q) {
            lbmWritePop(fPop, (size_t)q * total + idx, q, lbmFeqDev(q, 1.0f, uwx, uwy, uwz, usqr));
        }
    }
}

template <typename PopT>
__global__ void lbmComputeVelKernel(const PopT* __restrict__ fSrc,
                                    const unsigned char* __restrict__ solid,
                                    float* __restrict__ outRho,
                                    float* __restrict__ outUx,
                                    float* __restrict__ outUy,
                                    float* __restrict__ outUz,
                                    int nx, int ny, int nz)
{
    const int x = (int)(blockIdx.x * blockDim.x + threadIdx.x);
    const int y = (int)(blockIdx.y * blockDim.y + threadIdx.y);
    const int z = (int)(blockIdx.z * blockDim.z + threadIdx.z);
    if (x >= nx || y >= ny || z >= nz) return;
    const size_t total = (size_t)nx * (size_t)ny * (size_t)nz;
    const size_t idx = ((size_t)z * (size_t)ny + (size_t)y) * (size_t)nx + (size_t)x;
    if (solid[idx]) {
        outRho[idx] = 1.0f;
        outUx[idx] = 0.0f; outUy[idx] = 0.0f; outUz[idx] = 0.0f;
        return;
    }
    float rho = 0.0f, ux = 0.0f, uy = 0.0f, uz = 0.0f;
    for (int q = 0; q < 19; ++q) {
        const float v = lbmReadPop(fSrc, (size_t)q * total + idx, q);
        rho += v;
        ux  += v * (float)d_lbmCx[q];
        uy  += v * (float)d_lbmCy[q];
        uz  += v * (float)d_lbmCz[q];
    }
    if (!(rho > 0.5f && rho < 1.5f)) {
        outRho[idx] = 1.0f;
        outUx[idx] = 0.0f; outUy[idx] = 0.0f; outUz[idx] = 0.0f;
    } else {
        const float invR = 1.0f / rho;
        outRho[idx] = rho;
        outUx[idx] = ux * invR; outUy[idx] = uy * invR; outUz[idx] = uz * invR;
    }
}

template <typename PopT>
__global__ void lbmD3Q19StepKernel(const PopT* __restrict__ fSrc,
                                   PopT* __restrict__ fDst,
                                   const unsigned char* __restrict__ solid,
                                   const float* __restrict__ dSDF,
                                   float* __restrict__ outRho,
                                   float* __restrict__ outUx,
                                   float* __restrict__ outUy,
                                   float* __restrict__ outUz,
                                   double* __restrict__ memAccum,
                                   int nx, int ny, int nz,
                                   float tau, float smagC, float waleC, int turbModel,
                                   float inUx, float inUy, float inUz,
                                   int flowAxis, int flowSign,
                                   int spongeLayers, float spongeStrength,
                                   int collisionMode, int periodicX, int periodicZ,
                                   int useBFL, int useWallModel,
                                   float nuOverDy, float velScale, float rhoOut,
                                   int movingBodyActive, float3 comCell, float3 linVelLB, float3 angVelLB,
                                   int writeMacro)
{
    const int x = (int)(blockIdx.x * blockDim.x + threadIdx.x);
    const int y = (int)(blockIdx.y * blockDim.y + threadIdx.y);
    const int z = (int)(blockIdx.z * blockDim.z + threadIdx.z);
    const bool inBounds = (x < nx && y < ny && z < nz);
    const size_t total = (size_t)nx * (size_t)ny * (size_t)nz;
    const size_t idx = inBounds ? (((size_t)z * (size_t)ny + (size_t)y) * (size_t)nx + (size_t)x) : 0;

    double locMem[6] = { 0.0, 0.0, 0.0, 0.0, 0.0, 0.0 };
    bool hasWallMem = false;

    if (inBounds && solid[idx]) {
        if (writeMacro) {
            outRho[idx] = 1.0f;
            outUx[idx] = 0.0f; outUy[idx] = 0.0f; outUz[idx] = 0.0f;
        }
    } else if (inBounds) {
        // Boundary conditions on inlet / outlet faces along flowAxis
        const int coord = (flowAxis == 0) ? x : ((flowAxis == 1) ? y : z);
        const int maxC  = (flowAxis == 0) ? nx : ((flowAxis == 1) ? ny : nz);
        const bool isInlet  = !(flowAxis == 0 && periodicX) && !(flowAxis == 2 && periodicZ) &&
                              ((flowSign > 0) ? (coord == 0) : (coord == maxC - 1));
        const bool isOutlet = !(flowAxis == 0 && periodicX) && !(flowAxis == 2 && periodicZ) &&
                              ((flowSign > 0) ? (coord == maxC - 1) : (coord == 0));

        // Pull-streaming + BFL curved bounce-back / half-way bounce-back + moving-wall BFL + MEM
        const float phiF = (useBFL && dSDF) ? dSDF[idx] : 0.0f;
        const float rhoWHere = outRho ? fminf(1.5f, fmaxf(0.5f, outRho[idx])) : 1.0f;
        float fi[19];
        for (int q = 0; q < 19; ++q) {
            int sx = x - d_lbmCx[q];
            const int sy = y - d_lbmCy[q];
            int sz = z - d_lbmCz[q];
            bool oobX = (sx < 0 || sx >= nx);
            const bool oobY = (sy < 0 || sy >= ny);
            bool oobZ = (sz < 0 || sz >= nz);
            if (oobX && periodicX) { sx = (sx + nx) % nx; oobX = false; }
            if (oobZ && periodicZ) { sz = (sz + nz) % nz; oobZ = false; }
            if (oobX || oobY || oobZ) {
                const bool oobFlow = (flowAxis == 0) ? oobX : ((flowAxis == 1) ? oobY : oobZ);
                if (!oobFlow) {
                    int rq = q;
                    if (oobX) rq = d_lbmReflX[rq];
                    if (oobY) rq = d_lbmReflY[rq];
                    if (oobZ) rq = d_lbmReflZ[rq];
                    fi[q] = lbmReadPop(fSrc, (size_t)rq * total + idx, rq);
                } else {
                    fi[q] = lbmReadPop(fSrc, (size_t)q * total + idx, q);
                }
            } else {
                const size_t sIdx = ((size_t)sz * (size_t)ny + (size_t)sy) * (size_t)nx + (size_t)sx;
                const unsigned char sMask = solid[sIdx];
                if (sMask) {
                    const int qo = d_lbmOpp[q];
                    const float fOppHere = lbmReadPop(fSrc, (size_t)qo * total + idx, qo);
                    if (q == 0) {
                        fi[q] = fOppHere;
                    } else if (sMask & 1u) {
                        float qLink = 0.5f;
                        float fBounced = fOppHere;
                        if (useBFL && dSDF) {
                            const float phiS = dSDF[sIdx];
                            const float denom = phiF - phiS;
                            if (phiF > 0.0f && phiF < 1e5f && phiS <= 0.0f && denom > 1e-8f) {
                                qLink = fminf(0.95f, fmaxf(0.05f, phiF / denom));
                                if (qLink < 0.5f) {
                                    int fx2 = x + d_lbmCx[q];
                                    const int fy2 = y + d_lbmCy[q];
                                    int fz2 = z + d_lbmCz[q];
                                    if (periodicX && (fx2 < 0 || fx2 >= nx)) fx2 = (fx2 + nx) % nx;
                                    if (periodicZ && (fz2 < 0 || fz2 >= nz)) fz2 = (fz2 + nz) % nz;
                                    if (fx2 >= 0 && fx2 < nx && fy2 >= 0 && fy2 < ny && fz2 >= 0 && fz2 < nz) {
                                        const size_t f2Idx = ((size_t)fz2 * (size_t)ny + (size_t)fy2) * (size_t)nx + (size_t)fx2;
                                        if (!solid[f2Idx]) {
                                            fBounced = 2.0f * qLink * fOppHere
                                                     + (1.0f - 2.0f * qLink) * lbmReadPop(fSrc, (size_t)qo * total + f2Idx, qo);
                                        } else {
                                            qLink = 0.5f;
                                        }
                                    } else {
                                        qLink = 0.5f;
                                    }
                                } else {
                                    const float inv2q = 0.5f / qLink;
                                    fBounced = inv2q * fOppHere
                                             + (1.0f - inv2q) * lbmReadPop(fSrc, (size_t)q * total + idx, q);
                                }
                            }
                        }
                        const double rx = ((double)x + 0.5 - (double)qLink * (double)d_lbmCx[q]) - (double)comCell.x;
                        const double ry = ((double)y + 0.5 - (double)qLink * (double)d_lbmCy[q]) - (double)comCell.y;
                        const double rz = ((double)z + 0.5 - (double)qLink * (double)d_lbmCz[q]) - (double)comCell.z;
                        if (movingBodyActive) {
                            double uwx = (double)linVelLB.x + ((double)angVelLB.y * rz - (double)angVelLB.z * ry);
                            double uwy = (double)linVelLB.y + ((double)angVelLB.z * rx - (double)angVelLB.x * rz);
                            double uwz = (double)linVelLB.z + ((double)angVelLB.x * ry - (double)angVelLB.y * rx);
                            const double uw2 = uwx*uwx + uwy*uwy + uwz*uwz;
                            if (uw2 > 0.0625) {
                                const double sc = 0.25 / sqrt(uw2);
                                uwx *= sc; uwy *= sc; uwz *= sc;
                            }
                            const double cuw = (double)d_lbmCx[q]*uwx + (double)d_lbmCy[q]*uwy + (double)d_lbmCz[q]*uwz;
                            const double wallGain = (useBFL && qLink >= 0.5f) ? (3.0 / (double)qLink) : 6.0;
                            fBounced += (float)(wallGain * (double)d_lbmW[q] * (double)rhoWHere * cuw);
                        }
                        fi[q] = fBounced;
                        if (memAccum) {
                            const double dm = (double)fOppHere + (double)fBounced - 2.0 * (double)d_lbmW[q];
                            const double dfx = -dm * (double)d_lbmCx[q];
                            const double dfy = -dm * (double)d_lbmCy[q];
                            const double dfz = -dm * (double)d_lbmCz[q];
                            locMem[0] += dfx;
                            locMem[1] += dfy;
                            locMem[2] += dfz;
                            locMem[3] += ry * dfz - rz * dfy;
                            locMem[4] += rz * dfx - rx * dfz;
                            locMem[5] += rx * dfy - ry * dfx;
                            hasWallMem = true;
                        }
                    } else {
                        fi[q] = fOppHere;
                    }
                } else {
                    fi[q] = lbmReadPop(fSrc, (size_t)q * total + sIdx, q);
                }
            }
        }

        if (isInlet) {
            const float usqr = inUx * inUx + inUy * inUy + inUz * inUz;
            for (int q = 0; q < 19; ++q) {
                const float feq = lbmFeqDev(q, 1.0f, inUx, inUy, inUz, usqr);
                lbmWritePop(fDst, (size_t)q * total + idx, q, feq);
            }
            if (writeMacro) {
                outRho[idx] = 1.0f;
                outUx[idx] = inUx; outUy[idx] = inUy; outUz[idx] = inUz;
            }
        } else {

    // Guo (2002) Non-Equilibrium Extrapolation at outlet with PI mass-controller rhoOut
    if (isOutlet && maxC >= 3) {
        const int nbx = (flowAxis == 0) ? (x - flowSign) : x;
        const int nby = (flowAxis == 1) ? (y - flowSign) : y;
        const int nbz = (flowAxis == 2) ? (z - flowSign) : z;
        const size_t nbIdx = ((size_t)nbz * (size_t)ny + (size_t)nby) * (size_t)nx + (size_t)nbx;
        if (!solid[nbIdx]) {
            float rhoNb = 0.0f, uxNb = 0.0f, uyNb = 0.0f, uzNb = 0.0f;
            float fNb[19];
            for (int q = 0; q < 19; ++q) {
                const float v = lbmReadPop(fSrc, (size_t)q * total + nbIdx, q);
                fNb[q] = v;
                rhoNb += v;
                uxNb += v * (float)d_lbmCx[q];
                uyNb += v * (float)d_lbmCy[q];
                uzNb += v * (float)d_lbmCz[q];
            }
            if (!(rhoNb > 0.7f && rhoNb < 1.3f)) rhoNb = 1.0f;
            const float invRNb = 1.0f / rhoNb;
            uxNb *= invRNb; uyNb *= invRNb; uzNb *= invRNb;
            float usNb = uxNb*uxNb + uyNb*uyNb + uzNb*uzNb;
            if (usNb > 0.08f) {
                const float sc = sqrtf(0.08f / usNb);
                uxNb *= sc; uyNb *= sc; uzNb *= sc;
                usNb = 0.08f;
            }
            const float rhoTarget = (rhoOut > 0.94f && rhoOut < 1.06f) ? rhoOut : 1.0f;
            for (int q = 0; q < 19; ++q) {
                const int cqFlow = (flowAxis == 0) ? d_lbmCx[q] : ((flowAxis == 1) ? d_lbmCy[q] : d_lbmCz[q]);
                if (cqFlow * flowSign < 0) {
                    const float feqOut = lbmFeqDev(q, rhoTarget, uxNb, uyNb, uzNb, usNb);
                    const float feqNb  = lbmFeqDev(q, rhoNb, uxNb, uyNb, uzNb, usNb);
                    fi[q] = feqOut + (fNb[q] - feqNb);
                }
            }
        }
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

    // Subgrid LES + Wall Model effective relaxation time (tauEff)
    float tauEff = tau;
    if (turbModel == 1 && waleC > 0.0f) {
        // WALE (Nicoud-Ducros 1999) + optional Werner-Wengle wall model on read-only outUx/Uy/Uz
        const int xm = periodicX ? (x == 0 ? nx - 1 : x - 1) : (x > 0 ? x - 1 : 0);
        const int xp = periodicX ? (x == nx - 1 ? 0 : x + 1) : (x < nx - 1 ? x + 1 : nx - 1);
        const int ym = (y > 0) ? y - 1 : 0;
        const int yp = (y < ny - 1) ? y + 1 : ny - 1;
        const int zm = periodicZ ? (z == 0 ? nz - 1 : z - 1) : (z > 0 ? z - 1 : 0);
        const int zp = periodicZ ? (z == nz - 1 ? 0 : z + 1) : (z < nz - 1 ? z + 1 : nz - 1);
        const size_t iXm = ((size_t)z * (size_t)ny + (size_t)y) * (size_t)nx + (size_t)xm;
        const size_t iXp = ((size_t)z * (size_t)ny + (size_t)y) * (size_t)nx + (size_t)xp;
        const size_t iYm = ((size_t)z * (size_t)ny + (size_t)ym) * (size_t)nx + (size_t)x;
        const size_t iYp = ((size_t)z * (size_t)ny + (size_t)yp) * (size_t)nx + (size_t)x;
        const size_t iZm = ((size_t)zm * (size_t)ny + (size_t)y) * (size_t)nx + (size_t)x;
        const size_t iZp = ((size_t)zp * (size_t)ny + (size_t)y) * (size_t)nx + (size_t)x;
        const bool nearWall = (solid[iXm] || solid[iXp] || solid[iYm] || solid[iYp] || solid[iZm] || solid[iZp]);
        float nut = 0.0f;
        if (nearWall) {
            if (useWallModel && nuOverDy > 0.0f) {
                const float nu0 = (tau - 0.5f) / 3.0f;
                const float u1LB = sqrtf(ux*ux + uy*uy + uz*uz);
                const float u1Phys = u1LB * velScale;
                const float uc = 0.5f * nuOverDy * 139.607f;
                if (u1Phys > uc && u1LB > 1e-6f) {
                    const float t1 = 7.23568f * powf(nuOverDy, 8.0f / 7.0f);
                    const float t2 = 0.137694f * powf(nuOverDy, 1.0f / 7.0f) * u1Phys;
                    const float tauWallOverRho = powf(t1 + t2, 1.75f);
                    const float nuEffLB = (tauWallOverRho / fmaxf(1e-6f, velScale * velScale)) * (0.5f / u1LB);
                    nut = fmaxf(0.0f, nuEffLB - nu0);
                }
            }
        } else if (x > 0 && x < nx - 1 && y > 0 && y < ny - 1 && z > 0 && z < nz - 1) {
            const float dux_dx = (outUx[iXp] - outUx[iXm]) * 0.5f;
            const float duy_dy = (outUy[iYp] - outUy[iYm]) * 0.5f;
            const float duz_dz = (outUz[iZp] - outUz[iZm]) * 0.5f;
            const float dux_dy = (outUx[iYp] - outUx[iYm]) * 0.5f;
            const float dux_dz = (outUx[iZp] - outUx[iZm]) * 0.5f;
            const float duy_dx = (outUy[iXp] - outUy[iXm]) * 0.5f;
            const float duy_dz = (outUy[iZp] - outUy[iZm]) * 0.5f;
            const float duz_dx = (outUz[iXp] - outUz[iXm]) * 0.5f;
            const float duz_dy = (outUz[iYp] - outUz[iYm]) * 0.5f;
            const float Sxx = dux_dx, Syy = duy_dy, Szz = duz_dz;
            const float Sxy = 0.5f*(dux_dy + duy_dx);
            const float Sxz = 0.5f*(dux_dz + duz_dx);
            const float Syz = 0.5f*(duy_dz + duz_dy);
            const float S2 = Sxx*Sxx + Syy*Syy + Szz*Szz + 2.0f*(Sxy*Sxy + Sxz*Sxz + Syz*Syz);
            const float gxx2 = dux_dx*dux_dx + dux_dy*duy_dx + dux_dz*duz_dx;
            const float gyy2 = duy_dx*dux_dy + duy_dy*duy_dy + duy_dz*duz_dy;
            const float gzz2 = duz_dx*dux_dz + duz_dy*duy_dz + duz_dz*duz_dz;
            const float gxy2 = dux_dx*dux_dy + dux_dy*duy_dy + dux_dz*duz_dy;
            const float gyx2 = duy_dx*dux_dx + duy_dy*duy_dx + duy_dz*duz_dx;
            const float gxz2 = dux_dx*dux_dz + dux_dy*duy_dz + dux_dz*duz_dz;
            const float gzx2 = duz_dx*dux_dx + duz_dy*duy_dx + duz_dz*duz_dx;
            const float gyz2 = duy_dx*dux_dz + duy_dy*duy_dz + duy_dz*duz_dz;
            const float gzy2 = duz_dx*dux_dy + duz_dy*duy_dy + duz_dz*duz_dy;
            const float tr3 = (gxx2 + gyy2 + gzz2) * (1.0f / 3.0f);
            const float Sdxx = gxx2 - tr3, Sdyy = gyy2 - tr3, Sdzz = gzz2 - tr3;
            const float Sdxy = 0.5f*(gxy2 + gyx2);
            const float Sdxz = 0.5f*(gxz2 + gzx2);
            const float Sdyz = 0.5f*(gyz2 + gzy2);
            const float Sd2 = Sdxx*Sdxx + Sdyy*Sdyy + Sdzz*Sdzz + 2.0f*(Sdxy*Sdxy + Sdxz*Sdxz + Sdyz*Sdyz);
            if (Sd2 > 1e-18f) {
                const float sqrtSd2 = sqrtf(Sd2);
                const float num = Sd2 * sqrtSd2;
                const float den = (S2 * S2 * sqrtf(S2)) + (Sd2 * sqrtf(sqrtSd2)) + 1e-24f;
                nut = (waleC * waleC) * (num / den);
            }
        }
        if (!isfinite(nut) || nut < 0.0f) nut = 0.0f;
        if (nut > 0.35f) nut = 0.35f;
        tauEff = tau + 3.0f * nut;
        if (tauEff < 0.502f) tauEff = 0.502f;
        if (tauEff > 5.0f)   tauEff = 5.0f;
    } else if (smagC > 0.0f) {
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
    const float omegaMinus = (collisionMode == 1 || collisionMode == 2)
        ? (1.0f / (0.5f + (3.0f / 16.0f) / fmaxf(1e-4f, tauEff - 0.5f)))
        : omegaPlus;

    float feqArr[19];
    for (int q = 0; q < 19; ++q) {
        feqArr[q] = lbmFeqDev(q, rho, ux, uy, uz, usqr);
    }

    if (collisionMode == 2) {
        // d'Humieres (2002) 19-moment orthogonal MRT
        const float s0 = fi[0];
        const float a1 = fi[1] + fi[2],  d1 = fi[1] - fi[2];
        const float a2 = fi[3] + fi[4],  d2 = fi[3] - fi[4];
        const float a3 = fi[5] + fi[6],  d3 = fi[5] - fi[6];
        const float b1 = fi[7]  + fi[8],  g1 = fi[7]  - fi[8];
        const float b2 = fi[9]  + fi[10], g2 = fi[9]  - fi[10];
        const float b3 = fi[11] + fi[12], g3 = fi[11] - fi[12];
        const float b4 = fi[13] + fi[14], g4 = fi[13] - fi[14];
        const float b5 = fi[15] + fi[16], g5 = fi[15] - fi[16];
        const float b6 = fi[17] + fi[18], g6 = fi[17] - fi[18];

        const float A = a1 + a2 + a3;
        const float B = b1 + b2 + b3 + b4 + b5 + b6;
        const float gx_d = g1 + g2 + g3 + g4;
        const float gy_d = g1 - g2 + g5 + g6;
        const float gz_d = g3 - g4 + g5 - g6;
        const float Bxy = b1 + b2, Bxz = b3 + b4, Byz = b5 + b6;
        const float PxxA = 2.0f*a1 - a2 - a3;
        const float PxxB = Bxy + Bxz - 2.0f*Byz;
        const float PwwA = a2 - a3;
        const float PwwB = Bxy - Bxz;

        float m[19];
        m[0]  = s0 + A + B;
        m[1]  = -30.0f*s0 - 11.0f*A + 8.0f*B;
        m[2]  =  12.0f*s0 - 4.0f*A + B;
        m[3]  = d1 + gx_d;   m[4]  = -4.0f*d1 + gx_d;
        m[5]  = d2 + gy_d;   m[6]  = -4.0f*d2 + gy_d;
        m[7]  = d3 + gz_d;   m[8]  = -4.0f*d3 + gz_d;
        m[9]  = PxxA + PxxB; m[10] = -2.0f*PxxA + PxxB;
        m[11] = PwwA + PwwB; m[12] = -2.0f*PwwA + PwwB;
        m[13] = b1 - b2;
        m[14] = b5 - b6;
        m[15] = b3 - b4;
        m[16] = (g1 + g2) - (g3 + g4);
        m[17] = -(g1 - g2) + (g5 + g6);
        m[18] = (g3 - g4) - (g5 - g6);

        const float invRho = (rho > 1e-6f) ? (1.0f / rho) : 1.0f;
        const float jx = rho * ux, jy = rho * uy, jz = rho * uz;
        const float j2 = jx*jx + jy*jy + jz*jz;
        float meq[19];
        meq[0]  = rho;
        meq[1]  = -11.0f * rho + 19.0f * j2 * invRho;
        meq[2]  =   3.0f * rho - 5.5f  * j2 * invRho;
        meq[3]  = jx; meq[4] = -(2.0f/3.0f) * jx;
        meq[5]  = jy; meq[6] = -(2.0f/3.0f) * jy;
        meq[7]  = jz; meq[8] = -(2.0f/3.0f) * jz;
        meq[9]  = (2.0f*jx*jx - jy*jy - jz*jz) * invRho;
        meq[10] = -0.5f * meq[9];
        meq[11] = (jy*jy - jz*jz) * invRho;
        meq[12] = -0.5f * meq[11];
        meq[13] = (jx * jy) * invRho;
        meq[14] = (jy * jz) * invRho;
        meq[15] = (jx * jz) * invRho;
        meq[16] = 0.0f; meq[17] = 0.0f; meq[18] = 0.0f;

        const float sRate[19] = {
            0.0f, 1.19f, 1.40f,
            0.0f, omegaMinus, 0.0f, omegaMinus, 0.0f, omegaMinus,
            omegaPlus, 1.40f, omegaPlus, 1.40f,
            omegaPlus, omegaPlus, omegaPlus,
            1.40f, 1.40f, 1.40f
        };
        float e[19];
        for (int r = 0; r < 19; ++r) {
            e[r] = d_lbmMrtInvD[r] * (m[r] - sRate[r] * (m[r] - meq[r]));
        }

        const float evA = e[0] - 11.0f*e[1] - 4.0f*e[2];
        const float evB = e[0] + 8.0f*e[1] + e[2];
        const float pxx_m = e[9] - 2.0f*e[10];
        const float pww_m = e[11] - 2.0f*e[12];
        const float ex = evA + 2.0f*pxx_m;
        const float ey = evA - pxx_m + pww_m;
        const float ez = evA - pxx_m - pww_m;
        const float ox = e[3] - 4.0f*e[4];
        const float oy = e[5] - 4.0f*e[6];
        const float oz = e[7] - 4.0f*e[8];
        const float pxx_p = e[9] + e[10];
        const float pww_p = e[11] + e[12];
        const float eb_xy = evB + pxx_p + pww_p;
        const float eb_xz = evB + pxx_p - pww_p;
        const float eb_yz = evB - 2.0f*pxx_p;
        const float e78 = eb_xy + e[13],   e910 = eb_xy - e[13];
        const float e1112 = eb_xz + e[15], e1314 = eb_xz - e[15];
        const float e1516 = eb_yz + e[14], e1718 = eb_yz - e[14];
        const float uxp = e[3] + e[4], uyp = e[5] + e[6], uzp = e[7] + e[8];
        const float o78   = uxp + uyp + e[16] - e[17];
        const float o910  = uxp - uyp + e[16] + e[17];
        const float o1112 = uxp + uzp - e[16] + e[18];
        const float o1314 = uxp - uzp - e[16] - e[18];
        const float o1516 = uyp + uzp + e[17] - e[18];
        const float o1718 = uyp - uzp + e[17] + e[18];

        float out[19];
        out[0]  = e[0] - 30.0f*e[1] + 12.0f*e[2];
        out[1]  = ex + ox;    out[2]  = ex - ox;
        out[3]  = ey + oy;    out[4]  = ey - oy;
        out[5]  = ez + oz;    out[6]  = ez - oz;
        out[7]  = e78 + o78;  out[8]  = e78 - o78;
        out[9]  = e910 + o910;out[10] = e910 - o910;
        out[11] = e1112+o1112;out[12] = e1112-o1112;
        out[13] = e1314+o1314;out[14] = e1314-o1314;
        out[15] = e1516+o1516;out[16] = e1516-o1516;
        out[17] = e1718+o1718;out[18] = e1718-o1718;
        for (int q = 0; q < 19; ++q) {
            lbmWritePop(fDst, (size_t)q * total + idx, q, isfinite(out[q]) ? out[q] : feqArr[q]);
        }
    } else if (collisionMode == 3) {
        // Latt-Chopard (2006) 2nd-order Hermite regularized
        float Pxx = 0.0f, Pyy = 0.0f, Pzz = 0.0f, Pxy = 0.0f, Pxz = 0.0f, Pyz = 0.0f;
        for (int q = 0; q < 19; ++q) {
            const float fneq = fi[q] - feqArr[q];
            const float cx = (float)d_lbmCx[q], cy = (float)d_lbmCy[q], cz = (float)d_lbmCz[q];
            Pxx += cx * cx * fneq; Pyy += cy * cy * fneq; Pzz += cz * cz * fneq;
            Pxy += cx * cy * fneq; Pxz += cx * cz * fneq; Pyz += cy * cz * fneq;
        }
        const float oneMinusOmega = 1.0f - omegaPlus;
        const float third = 1.0f / 3.0f;
        for (int q = 0; q < 19; ++q) {
            const float cx = (float)d_lbmCx[q], cy = (float)d_lbmCy[q], cz = (float)d_lbmCz[q];
            const float pi1 = (cx*cx - third)*Pxx + (cy*cy - third)*Pyy + (cz*cz - third)*Pzz
                            + 2.0f*(cx*cy*Pxy + cx*cz*Pxz + cy*cz*Pyz);
            const float f1Reg = 4.5f * d_lbmW[q] * pi1;
            const float fn = feqArr[q] + oneMinusOmega * f1Reg;
            lbmWritePop(fDst, (size_t)q * total + idx, q, isfinite(fn) ? fn : feqArr[q]);
        }
    } else if (collisionMode == 1) {
        for (int q = 0; q < 19; ++q) {
            const int qo = d_lbmOpp[q];
            const float fPlus  = 0.5f * (fi[q] + fi[qo]);
            const float fMinus = 0.5f * (fi[q] - fi[qo]);
            const float feqPlus  = 0.5f * (feqArr[q] + feqArr[qo]);
            const float feqMinus = 0.5f * (feqArr[q] - feqArr[qo]);
            const float fn = fi[q] - omegaPlus * (fPlus - feqPlus) - omegaMinus * (fMinus - feqMinus);
            lbmWritePop(fDst, (size_t)q * total + idx, q, fn);
        }
    } else {
        for (int q = 0; q < 19; ++q) {
            const float fn = fi[q] - omegaPlus * (fi[q] - feqArr[q]);
            lbmWritePop(fDst, (size_t)q * total + idx, q, fn);
        }
    }

    if (writeMacro) {
        outRho[idx] = rho;
        outUx[idx] = ux; outUy[idx] = uy; outUz[idx] = uz;
    }
    } // end else (!isInlet)
    } // end else if (inBounds && !solid)

    if (memAccum) {
        const int tid = (threadIdx.z * blockDim.y + threadIdx.y) * blockDim.x + threadIdx.x;
        if (__syncthreads_or(hasWallMem ? 1 : 0)) {
            __shared__ double smem[256];
            for (int k = 0; k < 6; ++k) {
                smem[tid] = locMem[k];
                __syncthreads();
                for (int off = 128; off > 0; off >>= 1) {
                    if (tid < off) smem[tid] += smem[tid + off];
                    __syncthreads();
                }
                if (tid == 0 && smem[0] != 0.0) {
                    atomicAddDoubleDev(&memAccum[k], smem[0]);
                }
                __syncthreads();
            }
        }
    }
}

static void drainCopyStream() {
    if (g_copyInFlight && g_evCopyDone) {
        cudaEventSynchronize(g_evCopyDone);
        g_copyInFlight = 0;
    }
}

extern "C" void cudaLbmShutdown() {
    if (g_streamCompute) { cudaStreamSynchronize(g_streamCompute); }
    if (g_streamCopy)    { cudaStreamSynchronize(g_streamCopy); }
    g_copyInFlight = 0;
    if (g_evStepDone)    { cudaEventDestroy(g_evStepDone); g_evStepDone = nullptr; }
    if (g_evCopyDone)    { cudaEventDestroy(g_evCopyDone); g_evCopyDone = nullptr; }
    if (g_streamCompute) { cudaStreamDestroy(g_streamCompute); g_streamCompute = nullptr; }
    if (g_streamCopy)    { cudaStreamDestroy(g_streamCopy);    g_streamCopy = nullptr; }
    if (g_hPinMem)   { cudaFreeHost(g_hPinMem);   g_hPinMem = nullptr; }
    if (g_hPinRho)   { cudaFreeHost(g_hPinRho);   g_hPinRho = nullptr; }
    if (g_hPinUx)    { cudaFreeHost(g_hPinUx);    g_hPinUx = nullptr; }
    if (g_hPinUy)    { cudaFreeHost(g_hPinUy);    g_hPinUy = nullptr; }
    if (g_hPinUz)    { cudaFreeHost(g_hPinUz);    g_hPinUz = nullptr; }
    if (g_dMemAccum) { cudaFree(g_dMemAccum); g_dMemAccum = nullptr; }
    if (g_dLbmF0)    { cudaFree(g_dLbmF0);    g_dLbmF0 = nullptr; }
    if (g_dLbmF1)    { cudaFree(g_dLbmF1);    g_dLbmF1 = nullptr; }
    if (g_dLbmG0)    { cudaFree(g_dLbmG0);    g_dLbmG0 = nullptr; }
    if (g_dLbmG1)    { cudaFree(g_dLbmG1);    g_dLbmG1 = nullptr; }
    if (g_dLbmSolid) { cudaFree(g_dLbmSolid); g_dLbmSolid = nullptr; }
    if (g_dLbmSDF)   { cudaFree(g_dLbmSDF);   g_dLbmSDF = nullptr; }
    if (g_dLbmRho)   { cudaFree(g_dLbmRho);   g_dLbmRho = nullptr; }
    if (g_dLbmUx)    { cudaFree(g_dLbmUx);    g_dLbmUx = nullptr; }
    if (g_dLbmUy)    { cudaFree(g_dLbmUy);    g_dLbmUy = nullptr; }
    if (g_dLbmUz)    { cudaFree(g_dLbmUz);    g_dLbmUz = nullptr; }
    if (g_dSnapRho)  { cudaFree(g_dSnapRho);  g_dSnapRho = nullptr; }
    if (g_dSnapUx)   { cudaFree(g_dSnapUx);   g_dSnapUx = nullptr; }
    if (g_dSnapUy)   { cudaFree(g_dSnapUy);   g_dSnapUy = nullptr; }
    if (g_dSnapUz)   { cudaFree(g_dSnapUz);   g_dSnapUz = nullptr; }
    if (g_dPartPos)  { cudaFree(g_dPartPos);  g_dPartPos = nullptr; g_capPartPos = 0; }
    g_dLbmUseFp16 = 0;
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
    g_dLbmUseFp16 = cfg->useFp16 ? 1 : 0;
    if (g_dLbmUseFp16) {
        if ((e = cudaMalloc(&g_dLbmG0, 19 * total * sizeof(__half))) != cudaSuccess) return fail(e, __FILE__, __LINE__);
        if ((e = cudaMalloc(&g_dLbmG1, 19 * total * sizeof(__half))) != cudaSuccess) return fail(e, __FILE__, __LINE__);
    } else {
        if ((e = cudaMalloc(&g_dLbmF0, 19 * total * sizeof(float))) != cudaSuccess) return fail(e, __FILE__, __LINE__);
        if ((e = cudaMalloc(&g_dLbmF1, 19 * total * sizeof(float))) != cudaSuccess) return fail(e, __FILE__, __LINE__);
    }
    if ((e = cudaMalloc(&g_dLbmSolid, total * sizeof(unsigned char))) != cudaSuccess) return fail(e, __FILE__, __LINE__);
    if ((e = cudaMalloc(&g_dLbmRho,   total * sizeof(float))) != cudaSuccess) return fail(e, __FILE__, __LINE__);
    if ((e = cudaMalloc(&g_dLbmUx,    total * sizeof(float))) != cudaSuccess) return fail(e, __FILE__, __LINE__);
    if ((e = cudaMalloc(&g_dLbmUy,    total * sizeof(float))) != cudaSuccess) return fail(e, __FILE__, __LINE__);
    if ((e = cudaMalloc(&g_dLbmUz,    total * sizeof(float))) != cudaSuccess) return fail(e, __FILE__, __LINE__);
    if ((e = cudaMalloc(&g_dMemAccum, 6 * sizeof(double)))    != cudaSuccess) return fail(e, __FILE__, __LINE__);

    if ((e = cudaStreamCreateWithFlags(&g_streamCompute, cudaStreamNonBlocking)) != cudaSuccess) return fail(e, __FILE__, __LINE__);
    if ((e = cudaStreamCreateWithFlags(&g_streamCopy,    cudaStreamNonBlocking)) != cudaSuccess) return fail(e, __FILE__, __LINE__);
    if ((e = cudaEventCreateWithFlags(&g_evStepDone, cudaEventDisableTiming))    != cudaSuccess) return fail(e, __FILE__, __LINE__);
    if ((e = cudaEventCreateWithFlags(&g_evCopyDone, cudaEventDisableTiming))    != cudaSuccess) return fail(e, __FILE__, __LINE__);

    if (cudaHostAlloc(&g_hPinMem, 6 * sizeof(double), cudaHostAllocDefault) != cudaSuccess) {
        g_hPinMem = nullptr;
        cudaGetLastError();
    }
    if (cudaHostAlloc(&g_hPinRho, total * sizeof(float), cudaHostAllocDefault) != cudaSuccess ||
        cudaHostAlloc(&g_hPinUx,  total * sizeof(float), cudaHostAllocDefault) != cudaSuccess ||
        cudaHostAlloc(&g_hPinUy,  total * sizeof(float), cudaHostAllocDefault) != cudaSuccess ||
        cudaHostAlloc(&g_hPinUz,  total * sizeof(float), cudaHostAllocDefault) != cudaSuccess) {
        if (g_hPinRho) { cudaFreeHost(g_hPinRho); g_hPinRho = nullptr; }
        if (g_hPinUx)  { cudaFreeHost(g_hPinUx);  g_hPinUx = nullptr; }
        if (g_hPinUy)  { cudaFreeHost(g_hPinUy);  g_hPinUy = nullptr; }
        if (g_hPinUz)  { cudaFreeHost(g_hPinUz);  g_hPinUz = nullptr; }
        cudaGetLastError();
    }

    if (cfg->asyncFieldDownload && g_hPinRho) {
        if ((e = cudaMalloc(&g_dSnapRho, total * sizeof(float))) != cudaSuccess ||
            (e = cudaMalloc(&g_dSnapUx,  total * sizeof(float))) != cudaSuccess ||
            (e = cudaMalloc(&g_dSnapUy,  total * sizeof(float))) != cudaSuccess ||
            (e = cudaMalloc(&g_dSnapUz,  total * sizeof(float))) != cudaSuccess) {
            if (g_dSnapRho) { cudaFree(g_dSnapRho); g_dSnapRho = nullptr; }
            if (g_dSnapUx)  { cudaFree(g_dSnapUx);  g_dSnapUx = nullptr; }
            if (g_dSnapUy)  { cudaFree(g_dSnapUy);  g_dSnapUy = nullptr; }
            if (g_dSnapUz)  { cudaFree(g_dSnapUz);  g_dSnapUz = nullptr; }
            cudaGetLastError();
        }
    }

    if ((e = cudaMemcpy(g_dLbmSolid, solidMask, total * sizeof(unsigned char), cudaMemcpyHostToDevice)) != cudaSuccess)
        return fail(e, __FILE__, __LINE__);
    if (cfg->sdfHost) {
        if ((e = cudaMalloc(&g_dLbmSDF, total * sizeof(float))) != cudaSuccess) return fail(e, __FILE__, __LINE__);
        if ((e = cudaMemcpy(g_dLbmSDF, cfg->sdfHost, total * sizeof(float), cudaMemcpyHostToDevice)) != cudaSuccess)
            return fail(e, __FILE__, __LINE__);
    }

    if (g_dLbmUseFp16) {
        static const float h_lbmW[19] = {
            1.0f/3.0f,
            1.0f/18.0f, 1.0f/18.0f, 1.0f/18.0f, 1.0f/18.0f, 1.0f/18.0f, 1.0f/18.0f,
            1.0f/36.0f, 1.0f/36.0f, 1.0f/36.0f, 1.0f/36.0f, 1.0f/36.0f, 1.0f/36.0f,
            1.0f/36.0f, 1.0f/36.0f, 1.0f/36.0f, 1.0f/36.0f, 1.0f/36.0f, 1.0f/36.0f
        };
        const int bs = 256;
        const int nb = (int)((total + (size_t)bs - 1) / (size_t)bs);
        for (int q = 0; q < 19; ++q) {
            if ((e = cudaMemcpy(g_dLbmRho, fInit + (size_t)q * total, total * sizeof(float), cudaMemcpyHostToDevice)) != cudaSuccess)
                return fail(e, __FILE__, __LINE__);
            lbmF32ToG16Kernel<<<nb, bs, 0, g_streamCompute>>>(g_dLbmRho, g_dLbmG0 + (size_t)q * total, total, h_lbmW[q]);
            if ((e = cudaGetLastError()) != cudaSuccess) return fail(e, __FILE__, __LINE__);
        }
    } else {
        if ((e = cudaMemcpy(g_dLbmF0, fInit, 19 * total * sizeof(float), cudaMemcpyHostToDevice)) != cudaSuccess)
            return fail(e, __FILE__, __LINE__);
    }

    const dim3 block(8, 8, 4);
    const dim3 grid((unsigned int)((cfg->nx + 7) / 8),
                    (unsigned int)((cfg->ny + 7) / 8),
                    (unsigned int)((cfg->nz + 3) / 4));
    if (g_dLbmUseFp16) {
        lbmComputeVelKernel<__half><<<grid, block, 0, g_streamCompute>>>(
            g_dLbmG0, g_dLbmSolid, g_dLbmRho, g_dLbmUx, g_dLbmUy, g_dLbmUz, cfg->nx, cfg->ny, cfg->nz);
    } else {
        lbmComputeVelKernel<float><<<grid, block, 0, g_streamCompute>>>(
            g_dLbmF0, g_dLbmSolid, g_dLbmRho, g_dLbmUx, g_dLbmUy, g_dLbmUz, cfg->nx, cfg->ny, cfg->nz);
    }
    if ((e = cudaGetLastError()) != cudaSuccess) return fail(e, __FILE__, __LINE__);
    if ((e = cudaStreamSynchronize(g_streamCompute)) != cudaSuccess) return fail(e, __FILE__, __LINE__);

    g_dLbmCells = total;
    return 1;
}

extern "C" int cudaLbmStep(int steps, const CudaLbmConfig* cfg,
                           float* outRho, float* outUx, float* outUy, float* outUz) {
    if (!cfg || steps <= 0 || g_dLbmCells == 0) return 0;
    if (g_dLbmUseFp16 ? (!g_dLbmG0 || !g_dLbmG1) : (!g_dLbmF0 || !g_dLbmF1)) return 0;
    const size_t total = (size_t)cfg->nx * (size_t)cfg->ny * (size_t)cfg->nz;
    if (total != g_dLbmCells) return 0;

    if (cfg->outMemValid) *cfg->outMemValid = 0;
    if (cfg->outFieldsUpdated) *cfg->outFieldsUpdated = 0;

    const dim3 block(8, 8, 4);
    const dim3 grid((unsigned int)((cfg->nx + 7) / 8),
                    (unsigned int)((cfg->ny + 7) / 8),
                    (unsigned int)((cfg->nz + 3) / 4));

    const float3 comCell  = make_float3(cfg->comCell[0], cfg->comCell[1], cfg->comCell[2]);
    const float3 linVelLB = make_float3(cfg->movingLinVelLB[0], cfg->movingLinVelLB[1], cfg->movingLinVelLB[2]);
    const float3 angVelLB = make_float3(cfg->movingAngVelLB[0], cfg->movingAngVelLB[1], cfg->movingAngVelLB[2]);

    if (cfg->movingBodyActive && g_dDist && g_voxNx > 0 && g_voxNy > 0 && g_voxNz > 0) {
        LbmMat4Dev invM;
        for (int i = 0; i < 16; ++i) invM.m[i] = cfg->movingWorldToBody[i];
        if (g_dLbmUseFp16) {
            lbmMovingBodyKernel<__half><<<grid, block, 0, g_streamCompute>>>(
                g_dLbmG0, g_dLbmSolid, g_dLbmSDF, g_dDist,
                cfg->nx, cfg->ny, cfg->nz,
                g_voxNx, g_voxNy, g_voxNz,
                g_voxMinX, g_voxMinY, g_voxMinZ,
                g_voxCsX, g_voxCsY, g_voxCsZ,
                cfg->domainMin[0], cfg->domainMin[1], cfg->domainMin[2],
                cfg->domainCellSize[0], cfg->domainCellSize[1], cfg->domainCellSize[2],
                invM, comCell, linVelLB, angVelLB);
        } else {
            lbmMovingBodyKernel<float><<<grid, block, 0, g_streamCompute>>>(
                g_dLbmF0, g_dLbmSolid, g_dLbmSDF, g_dDist,
                cfg->nx, cfg->ny, cfg->nz,
                g_voxNx, g_voxNy, g_voxNz,
                g_voxMinX, g_voxMinY, g_voxMinZ,
                g_voxCsX, g_voxCsY, g_voxCsZ,
                cfg->domainMin[0], cfg->domainMin[1], cfg->domainMin[2],
                cfg->domainCellSize[0], cfg->domainCellSize[1], cfg->domainCellSize[2],
                invM, comCell, linVelLB, angVelLB);
        }
        cudaError_t em = cudaGetLastError();
        if (em != cudaSuccess) { cudaRecordErrorAt(em, __FILE__, __LINE__); cudaLbmShutdown(); return 0; }
    }

    const bool waleActive = (cfg->turbulenceModel == 1 && cfg->waleC > 0.0f);
    const bool wantMem = (cfg->computeMem != 0 && cfg->outMemForceMoment != nullptr && g_dMemAccum != nullptr);

    for (int s = 0; s < steps; ++s) {
        if (waleActive) {
            if (g_dLbmUseFp16) {
                lbmComputeVelKernel<__half><<<grid, block, 0, g_streamCompute>>>(
                    g_dLbmG0, g_dLbmSolid, g_dLbmRho, g_dLbmUx, g_dLbmUy, g_dLbmUz,
                    cfg->nx, cfg->ny, cfg->nz);
            } else {
                lbmComputeVelKernel<float><<<grid, block, 0, g_streamCompute>>>(
                    g_dLbmF0, g_dLbmSolid, g_dLbmRho, g_dLbmUx, g_dLbmUy, g_dLbmUz,
                    cfg->nx, cfg->ny, cfg->nz);
            }
            cudaError_t ew = cudaGetLastError();
            if (ew != cudaSuccess) { cudaRecordErrorAt(ew, __FILE__, __LINE__); cudaLbmShutdown(); return 0; }
        }
        const bool isLast = (s == steps - 1);
        double* memPtr = (wantMem && isLast) ? g_dMemAccum : nullptr;
        if (memPtr) {
            cudaError_t ez = cudaMemsetAsync(g_dMemAccum, 0, 6 * sizeof(double), g_streamCompute);
            if (ez != cudaSuccess) { cudaRecordErrorAt(ez, __FILE__, __LINE__); cudaLbmShutdown(); return 0; }
        }
        const int writeMacro = (!waleActive && isLast) ? 1 : 0;
        if (g_dLbmUseFp16) {
            lbmD3Q19StepKernel<__half><<<grid, block, 0, g_streamCompute>>>(
                g_dLbmG0, g_dLbmG1, g_dLbmSolid, g_dLbmSDF,
                g_dLbmRho, g_dLbmUx, g_dLbmUy, g_dLbmUz, memPtr,
                cfg->nx, cfg->ny, cfg->nz,
                cfg->tau, cfg->smagorinskyC, cfg->waleC, cfg->turbulenceModel,
                cfg->inUx, cfg->inUy, cfg->inUz,
                cfg->flowAxis, cfg->flowSign,
                cfg->spongeLayers, cfg->spongeStrength,
                cfg->collisionMode, cfg->periodicX, cfg->periodicZ,
                (cfg->useCurvedBoundary && g_dLbmSDF) ? 1 : 0, cfg->useWallModel,
                cfg->nuOverDy, cfg->velScale, cfg->rhoOut,
                cfg->movingBodyActive ? 1 : 0, comCell, linVelLB, angVelLB,
                writeMacro);
            __half* tmp = g_dLbmG0; g_dLbmG0 = g_dLbmG1; g_dLbmG1 = tmp;
        } else {
            lbmD3Q19StepKernel<float><<<grid, block, 0, g_streamCompute>>>(
                g_dLbmF0, g_dLbmF1, g_dLbmSolid, g_dLbmSDF,
                g_dLbmRho, g_dLbmUx, g_dLbmUy, g_dLbmUz, memPtr,
                cfg->nx, cfg->ny, cfg->nz,
                cfg->tau, cfg->smagorinskyC, cfg->waleC, cfg->turbulenceModel,
                cfg->inUx, cfg->inUy, cfg->inUz,
                cfg->flowAxis, cfg->flowSign,
                cfg->spongeLayers, cfg->spongeStrength,
                cfg->collisionMode, cfg->periodicX, cfg->periodicZ,
                (cfg->useCurvedBoundary && g_dLbmSDF) ? 1 : 0, cfg->useWallModel,
                cfg->nuOverDy, cfg->velScale, cfg->rhoOut,
                cfg->movingBodyActive ? 1 : 0, comCell, linVelLB, angVelLB,
                writeMacro);
            float* tmp = g_dLbmF0; g_dLbmF0 = g_dLbmF1; g_dLbmF1 = tmp;
        }
        cudaError_t e = cudaGetLastError();
        if (e != cudaSuccess) { cudaRecordErrorAt(e, __FILE__, __LINE__); cudaLbmShutdown(); return 0; }
    }

    if (waleActive) {
        if (g_dLbmUseFp16) {
            lbmComputeVelKernel<__half><<<grid, block, 0, g_streamCompute>>>(
                g_dLbmG0, g_dLbmSolid, g_dLbmRho, g_dLbmUx, g_dLbmUy, g_dLbmUz,
                cfg->nx, cfg->ny, cfg->nz);
        } else {
            lbmComputeVelKernel<float><<<grid, block, 0, g_streamCompute>>>(
                g_dLbmF0, g_dLbmSolid, g_dLbmRho, g_dLbmUx, g_dLbmUy, g_dLbmUz,
                cfg->nx, cfg->ny, cfg->nz);
        }
        cudaError_t ef = cudaGetLastError();
        if (ef != cudaSuccess) { cudaRecordErrorAt(ef, __FILE__, __LINE__); cudaLbmShutdown(); return 0; }
    }

    if (wantMem) {
        cudaError_t e;
        if (g_hPinMem) {
            if ((e = cudaMemcpyAsync(g_hPinMem, g_dMemAccum, 6 * sizeof(double), cudaMemcpyDeviceToHost, g_streamCompute)) != cudaSuccess ||
                (e = cudaStreamSynchronize(g_streamCompute)) != cudaSuccess) {
                cudaRecordErrorAt(e, __FILE__, __LINE__); cudaLbmShutdown(); return 0;
            }
            std::memcpy(cfg->outMemForceMoment, g_hPinMem, 6 * sizeof(double));
        } else {
            if ((e = cudaStreamSynchronize(g_streamCompute)) != cudaSuccess ||
                (e = cudaMemcpy(cfg->outMemForceMoment, g_dMemAccum, 6 * sizeof(double), cudaMemcpyDeviceToHost)) != cudaSuccess) {
                cudaRecordErrorAt(e, __FILE__, __LINE__); cudaLbmShutdown(); return 0;
            }
        }
        if (cfg->outMemValid) *cfg->outMemValid = 1;
    }

    if (outRho && outUx && outUy && outUz) {
        cudaError_t e;
        const bool canAsync = (cfg->asyncFieldDownload != 0 && g_hPinRho && g_hPinUx && g_hPinUy && g_hPinUz);
        if (canAsync && !g_dSnapRho) {
            if (cudaMalloc(&g_dSnapRho, total * sizeof(float)) != cudaSuccess ||
                cudaMalloc(&g_dSnapUx,  total * sizeof(float)) != cudaSuccess ||
                cudaMalloc(&g_dSnapUy,  total * sizeof(float)) != cudaSuccess ||
                cudaMalloc(&g_dSnapUz,  total * sizeof(float)) != cudaSuccess) {
                if (g_dSnapRho) { cudaFree(g_dSnapRho); g_dSnapRho = nullptr; }
                if (g_dSnapUx)  { cudaFree(g_dSnapUx);  g_dSnapUx = nullptr; }
                if (g_dSnapUy)  { cudaFree(g_dSnapUy);  g_dSnapUy = nullptr; }
                if (g_dSnapUz)  { cudaFree(g_dSnapUz);  g_dSnapUz = nullptr; }
                cudaGetLastError();
            }
        }
        if (canAsync && g_dSnapRho && g_dSnapUx && g_dSnapUy && g_dSnapUz) {
            if (g_copyInFlight) {
                if ((e = cudaEventSynchronize(g_evCopyDone)) != cudaSuccess) {
                    cudaRecordErrorAt(e, __FILE__, __LINE__); cudaLbmShutdown(); return 0;
                }
                std::memcpy(outRho, g_hPinRho, total * sizeof(float));
                std::memcpy(outUx,  g_hPinUx,  total * sizeof(float));
                std::memcpy(outUy,  g_hPinUy,  total * sizeof(float));
                std::memcpy(outUz,  g_hPinUz,  total * sizeof(float));
                if (cfg->outFieldsUpdated) *cfg->outFieldsUpdated = 1;
                g_copyInFlight = 0;
            }
            if ((e = cudaMemcpyAsync(g_dSnapRho, g_dLbmRho, total * sizeof(float), cudaMemcpyDeviceToDevice, g_streamCompute)) != cudaSuccess ||
                (e = cudaMemcpyAsync(g_dSnapUx,  g_dLbmUx,  total * sizeof(float), cudaMemcpyDeviceToDevice, g_streamCompute)) != cudaSuccess ||
                (e = cudaMemcpyAsync(g_dSnapUy,  g_dLbmUy,  total * sizeof(float), cudaMemcpyDeviceToDevice, g_streamCompute)) != cudaSuccess ||
                (e = cudaMemcpyAsync(g_dSnapUz,  g_dLbmUz,  total * sizeof(float), cudaMemcpyDeviceToDevice, g_streamCompute)) != cudaSuccess ||
                (e = cudaEventRecord(g_evStepDone, g_streamCompute)) != cudaSuccess ||
                (e = cudaStreamWaitEvent(g_streamCopy, g_evStepDone, 0)) != cudaSuccess ||
                (e = cudaMemcpyAsync(g_hPinRho, g_dSnapRho, total * sizeof(float), cudaMemcpyDeviceToHost, g_streamCopy)) != cudaSuccess ||
                (e = cudaMemcpyAsync(g_hPinUx,  g_dSnapUx,  total * sizeof(float), cudaMemcpyDeviceToHost, g_streamCopy)) != cudaSuccess ||
                (e = cudaMemcpyAsync(g_hPinUy,  g_dSnapUy,  total * sizeof(float), cudaMemcpyDeviceToHost, g_streamCopy)) != cudaSuccess ||
                (e = cudaMemcpyAsync(g_hPinUz,  g_dSnapUz,  total * sizeof(float), cudaMemcpyDeviceToHost, g_streamCopy)) != cudaSuccess ||
                (e = cudaEventRecord(g_evCopyDone, g_streamCopy)) != cudaSuccess) {
                cudaRecordErrorAt(e, __FILE__, __LINE__); cudaLbmShutdown(); return 0;
            }
            g_copyInFlight = 1;
        } else {
            drainCopyStream();
            if (g_hPinRho && g_hPinUx && g_hPinUy && g_hPinUz) {
                if ((e = cudaMemcpyAsync(g_hPinRho, g_dLbmRho, total * sizeof(float), cudaMemcpyDeviceToHost, g_streamCompute)) != cudaSuccess ||
                    (e = cudaMemcpyAsync(g_hPinUx,  g_dLbmUx,  total * sizeof(float), cudaMemcpyDeviceToHost, g_streamCompute)) != cudaSuccess ||
                    (e = cudaMemcpyAsync(g_hPinUy,  g_dLbmUy,  total * sizeof(float), cudaMemcpyDeviceToHost, g_streamCompute)) != cudaSuccess ||
                    (e = cudaMemcpyAsync(g_hPinUz,  g_dLbmUz,  total * sizeof(float), cudaMemcpyDeviceToHost, g_streamCompute)) != cudaSuccess ||
                    (e = cudaStreamSynchronize(g_streamCompute)) != cudaSuccess) {
                    cudaRecordErrorAt(e, __FILE__, __LINE__); cudaLbmShutdown(); return 0;
                }
                std::memcpy(outRho, g_hPinRho, total * sizeof(float));
                std::memcpy(outUx,  g_hPinUx,  total * sizeof(float));
                std::memcpy(outUy,  g_hPinUy,  total * sizeof(float));
                std::memcpy(outUz,  g_hPinUz,  total * sizeof(float));
            } else {
                if ((e = cudaStreamSynchronize(g_streamCompute)) != cudaSuccess ||
                    (e = cudaMemcpy(outRho, g_dLbmRho, total * sizeof(float), cudaMemcpyDeviceToHost)) != cudaSuccess ||
                    (e = cudaMemcpy(outUx,  g_dLbmUx,  total * sizeof(float), cudaMemcpyDeviceToHost)) != cudaSuccess ||
                    (e = cudaMemcpy(outUy,  g_dLbmUy,  total * sizeof(float), cudaMemcpyDeviceToHost)) != cudaSuccess ||
                    (e = cudaMemcpy(outUz,  g_dLbmUz,  total * sizeof(float), cudaMemcpyDeviceToHost)) != cudaSuccess) {
                    cudaRecordErrorAt(e, __FILE__, __LINE__); cudaLbmShutdown(); return 0;
                }
            }
            if (cfg->outFieldsUpdated) *cfg->outFieldsUpdated = 1;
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
    cudaStream_t st = g_streamCompute;
    if (uploadFromHost) {
        if (!hPosXYZ) return 0;
        e = st ? cudaMemcpyAsync(g_dPartPos, hPosXYZ, (size_t)count * sizeof(float3), cudaMemcpyHostToDevice, st)
               : cudaMemcpy(g_dPartPos, hPosXYZ, (size_t)count * sizeof(float3), cudaMemcpyHostToDevice);
        if (e != cudaSuccess) { cudaRecordErrorAt(e, __FILE__, __LINE__); return 0; }
    }

    int clampedSub = (substeps < 1) ? 1 : (substeps > 8 ? 8 : substeps);
    const float dtSub = dt / (float)clampedSub;
    const int bs = 256;
    const int nb = (count + bs - 1) / bs;
    updateParticlesLbmKernel<<<nb, bs, 0, st>>>(g_dPartPos, count, dtSub, clampedSub,
                                                g_dLbmUx, g_dLbmUy, g_dLbmUz, *grid);
    e = cudaGetLastError();
    if (e != cudaSuccess) {
        cudaRecordErrorAt(e, __FILE__, __LINE__);
        return 0;
    }

    if (downloadToHost) {
        if (!hPosXYZ) return 0;
        if (st) {
            e = cudaMemcpyAsync(hPosXYZ, g_dPartPos, (size_t)count * sizeof(float3), cudaMemcpyDeviceToHost, st);
            if (e == cudaSuccess) e = cudaStreamSynchronize(st);
        } else {
            e = cudaMemcpy(hPosXYZ, g_dPartPos, (size_t)count * sizeof(float3), cudaMemcpyDeviceToHost);
        }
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