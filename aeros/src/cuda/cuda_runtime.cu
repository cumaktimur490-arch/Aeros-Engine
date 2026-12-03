// =====================================================
// Aeros Engine — CUDA runtime: диагностика ошибок, проба бэкенда,
// управление SDF-полем и общими буферами устройства.
// =====================================================
#include "cuda_internal.h"

using namespace aeros_cuda_detail;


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

namespace aeros_cuda_detail {
void cudaRecordErrorAt(cudaError_t e, const char* file, int line) {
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

} // namespace aeros_cuda_detail

extern "C" int cudaConsumeError(char* buf, int bufSize) {
    if (g_cudaErrCode == 0) return 0;
    if (buf && bufSize > 0) std::snprintf(buf, (size_t)bufSize, "%s", g_cudaErrMsg);
    int code = g_cudaErrCode;
    g_cudaErrCode = 0;
    g_cudaErrMsg[0] = '\0';
    return code;
}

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


namespace aeros_cuda_detail {
float* g_dDist = nullptr;
} // namespace aeros_cuda_detail
// ============ Host API ============
// Сколько ячеек SDF реально лежит в g_dDist. Нужно, чтобы ядро не читало поле
// по размерам новой сетки, если загрузить старое/новое поле не удалось.
namespace aeros_cuda_detail {
long long g_dDistCount = 0;
int   g_voxNx = 0, g_voxNy = 0, g_voxNz = 0;
float g_voxMinX = 0.0f, g_voxMinY = 0.0f, g_voxMinZ = 0.0f;
float g_voxCsX = 1.0f, g_voxCsY = 1.0f, g_voxCsZ = 1.0f;
} // namespace aeros_cuda_detail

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
namespace aeros_cuda_detail {
void validateDistField(const FlowParams& prm) {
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

bool ensureBuffer(float3** pp, size_t* cap, size_t need) {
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

} // namespace aeros_cuda_detail

extern "C" void cudaReleaseAll() {
    cudaReleaseParticleBuffers();
    if (g_dDist)  { cudaFree(g_dDist);  g_dDist = nullptr;  g_dDistCount = 0; }
    cudaLbmShutdown();
}

