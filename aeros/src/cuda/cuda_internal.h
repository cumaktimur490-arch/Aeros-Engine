#ifndef AEROS_CUDA_INTERNAL_H
#define AEROS_CUDA_INTERNAL_H
// =====================================================
// Aeros Engine — внутренние host-объявления модулей CUDA (без меж-TU __device__ вызовов).
// =====================================================

#include <cuda_runtime.h>
#include <cuda_fp16.h>
#include <device_launch_parameters.h>
#include <vector>
#include <iostream>
#include <cmath>
#include <cstdio>
#include <cstring>
#include "../flow_params.h"
#include "../cuda_api.h"

#define CUDA_CHECK(err) do { cudaError_t e=(err); if(e!=cudaSuccess){ \
    cudaRecordErrorAt(e, __FILE__, __LINE__); return; } } while(0)

#define CUDA_CHECK_RET0(err) do { cudaError_t e=(err); if(e!=cudaSuccess){ \
    cudaRecordErrorAt(e, __FILE__, __LINE__); return 0.0f; } } while(0)

namespace aeros_cuda_detail {
extern float* g_dDist;
extern long long g_dDistCount;
extern int   g_voxNx, g_voxNy, g_voxNz;
extern float g_voxMinX, g_voxMinY, g_voxMinZ;
extern float g_voxCsX, g_voxCsY, g_voxCsZ;

void cudaRecordErrorAt(cudaError_t e, const char* file, int line);
void validateDistField(const FlowParams& prm);
bool ensureBuffer(float3** pp, size_t* cap, size_t need);
void cudaReleaseParticleBuffers();
} // namespace aeros_cuda_detail

#endif // AEROS_CUDA_INTERNAL_H
