#ifndef CUDA_API_H
#define CUDA_API_H
// =====================================================
// Интерфейс CUDA-бэкенда (реализация в kernel.cu)
// =====================================================

#include <vector>

#include "flow_params.h"

extern "C" void computeVertexPressureCUDA(const std::vector<float>& vertices,
                                          const std::vector<float>& normals,
                                          std::vector<float>& outColors,
                                          int numVertices, const FlowParams& params);
extern "C" void setVoxelData(const int* voxel, const float* dist,
                             int nx, int ny, int nz,
                             float mnX, float mnY, float mnZ,
                             float csX, float csY, float csZ);

// =====================================================
// Диагностика CUDA-бэкенда (v1.25.0, режим отладки)
//
// Раньше любая ошибка CUDA печаталась в std::cerr, которого в сборке
// /SUBSYSTEM:WINDOWS не существует, и функция просто возвращалась: физика
// молча оставалась без результатов, а пользователь видел лишь "CUDA не работает".
// Теперь причина фиксируется и попадает в отладочный отчёт.
// =====================================================

struct CudaBackendInfo {
    int       compiledWithCuda;  // 1 = бинарь собран nvcc, 0 = CPU-заглушка (CPU_ONLY)
    int       deviceCount;       // сколько GPU увидела среда выполнения CUDA
    int       usable;            // 1 = тестовое ядро реально выполнилось на GPU
    int       ccMajor;           // compute capability (7.5 = Turing, 8.6 = Ampere)
    int       ccMinor;
    int       driverVersion;     // версия драйверного API CUDA, например 13020 = 13.2
    int       runtimeVersion;    // версия среды выполнения CUDA, которой собран бинарь
    long long totalMemoryMB;     // память GPU в МБ
    int       lastError;         // код последней ошибки (0 = успех)
    char      deviceName[128];   // имя GPU
    char      status[768];       // человекочитаемый вывод по-русски (для UI и отчёта)
};

// Полная проверка бэкенда: перечисляет GPU, читает свойства и ЗАПУСКАЕТ тестовое
// ядро (единственный честный способ поймать ошибку 209 "нет кода для этой
// архитектуры" до того, как она испортит физику).
extern "C" void cudaProbeBackend(CudaBackendInfo* out);

// v1.26.0 — освободить все буферы устройства. Вызывается при завершении работы:
// раньше поле SDF (g_dDist) не освобождалось никогда, а буферы частиц и вершин
// выделялись и освобождались каждый кадр.
extern "C" void cudaReleaseAll();

// Забрать описание последней ошибки CUDA (и сбросить его).
// Возвращает код ошибки, 0 = ошибок не было. Используется частицами/силами,
// чтобы при сбое GPU мгновенно переключиться на CPU и записать причину в журнал.
extern "C" int cudaConsumeError(char* buf, int bufSize);

// =====================================================
// CUDA D3Q19 LBM (v1.46.0): инициализация, батч шагов и очистка
// =====================================================
struct CudaLbmConfig {
    int   nx, ny, nz;
    float tau;
    float smagorinskyC;
    float inUx, inUy, inUz;
    int   flowAxis;
    int   flowSign;
    int   useConvectiveOutlet;
    int   spongeLayers;
    float spongeStrength;
    int   collisionMode;      // 0=BGK, 1=TRT, 2=MRT, 3=Regularized
    int   turbulenceModel;    // 0=Smagorinsky, 1=WALE
    float waleC;
    int   periodicX;
    int   periodicZ;
    int   useCurvedBoundary;  // Bouzidi-Firdaouss-Lallemand (BFL)
    int   useWallModel;       // Werner-Wengle (1993) wall model
    float nuOverDy;           // nuPhys / dxPhys for Werner-Wengle
    float velScale;           // physical velScale [m/s per LB unit]
    float rhoOut;             // Guo (2002) outlet target density (PI controller)
    const float* sdfHost;     // optional host SDF (nx*ny*nz) uploaded in cudaLbmInit

    // Связка №1: FP16 хранение g_i = f_i - w_i, 2 cudaStream_t DMA, GPU movingBody + GPU MEM
    int    useFp16;                // 1 = __half g_i=f_i-w_i в VRAM, арифметика в FP32
    int    asyncFieldDownload;     // 1 = асинхронная выгрузка 3D-полей через второй cudaStream_t
    int    computeMem;             // 1 = редукция MEM силы/момента в VRAM (48 байт D2H)
    double* outMemForceMoment;     // опц. [Fx, Fy, Fz, Mx, My, Mz] в решёточных единицах
    int*   outMemValid;            // 1 если outMemForceMoment обновлён
    int*   outFieldsUpdated;       // 1 если outRho/Ux/Uy/Uz обновлены новым DMA-снимком
    float  comCell[3];             // центр масс в ячейках домена для расчёта момента MEM
    int    movingBodyActive;       // 1 = перевокселизация по g_dDist + скорость стенки на GPU
    float  movingWorldToBody[16];  // обратная матрица позы (column-major 4x4)
    float  movingLinVelLB[3];      // линейная скорость тела в ед. решётки
    float  movingAngVelLB[3];      // угловая скорость тела в ед. решётки
    float  domainMin[3];           // lbmMinX, lbmMinY, lbmMinZ
    float  domainCellSize[3];      // lbmCellSizeX, lbmCellSizeY, lbmCellSizeZ
};

// =====================================================
// CUDA LBM Particle Advection (AI_PHYSICS_CONTRACT §4)
// Samples resident g_dLbmUx/Uy/Uz in VRAM with trilinear interpolation
// and integrates particle positions via RK4 up to 8 substeps/frame.
// =====================================================
struct CudaLbmVelocityGrid {
    int   nx, ny, nz;
    float minX, minY, minZ;
    float cellSize;
    float velScale;
    float freeUx, freeUy, freeUz;
};

extern "C" int  cudaLbmAvailable();
extern "C" int  cudaLbmInit(const unsigned char* solidMask, const float* fInit, const CudaLbmConfig* cfg);
extern "C" int  cudaLbmStep(int steps, const CudaLbmConfig* cfg,
                            float* outRho, float* outUx, float* outUy, float* outUz);
extern "C" void cudaLbmShutdown();
extern "C" int  cudaUpdateParticlesLBM(float* hPosXYZ, int count, float dt, int substeps,
                                       const CudaLbmVelocityGrid* grid, int uploadFromHost, int downloadToHost);

#endif // CUDA_API_H
