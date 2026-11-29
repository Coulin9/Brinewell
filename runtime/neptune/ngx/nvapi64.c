/*
 * Copyright 2026 Turing Software LLC
 * SPDX-License-Identifier: MIT
 *
 * Minimal nvapi64.dll: only nvapi_QueryInterface is exported, and only
 * the handful of functions a game needs to conclude "an NVIDIA driver
 * is present" for the NGX opt-in path.  A single process-local physical
 * GPU handle is reported; the driver version is a fixed compatibility
 * value, not the real host driver.  When the NGX payload does not pass
 * the process-side visibility check (npt_ngx_visible_for_process)
 * Initialize fails, matching the non-spoofed adapter identity the DXGI
 * side presents in that case.
 */

#include "npt_ngx_visibility.h"

#include <stdatomic.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(_WIN32)
#define COBJMACROS
#include <windows.h>
#include <dxgi.h>
#endif

typedef int32_t NvAPI_Status;
typedef uint32_t NvU32;
typedef void *NvPhysicalGpuHandle;
typedef char NvAPI_ShortString[64];

#define NVAPI_OK                    ((NvAPI_Status)0)
#define NVAPI_ERROR                 ((NvAPI_Status)-1)
#define NVAPI_INVALID_ARGUMENT      ((NvAPI_Status)-5)
#define NVAPI_API_NOT_INITIALIZED   ((NvAPI_Status)-4)
#define NVAPI_INCOMPATIBLE_STRUCT_VERSION ((NvAPI_Status)-9)

typedef struct {
   NvU32 version;
   NvU32 architecture;
   NvU32 implementation;
   NvU32 revision;
} NV_GPU_ARCH_INFO;

typedef struct {
   NvU32 version;
   void *pOSAdapterId;
   NvU32 physicalGpuCount;
   NvPhysicalGpuHandle physicalGpuHandles[64];
   NvU32 reserved[8];
} NV_LOGICAL_GPU_DATA;
_Static_assert(sizeof(NV_LOGICAL_GPU_DATA) == 568, "logical GPU data size");
_Static_assert(offsetof(NV_LOGICAL_GPU_DATA, physicalGpuHandles) == 24, "logical GPU handles offset");

typedef struct {
   NvU32 version;
   uint8_t bLowLatencyMode;
   uint8_t bFsVrr;
   uint8_t bCplVsyncOn;
   NvU32 sleepIntervalUs;
   uint8_t bUseGameSleep;
   uint8_t rsvd[121];
} NV_GET_SLEEP_STATUS_PARAMS;

_Static_assert(sizeof(NV_GPU_ARCH_INFO) == 16, "NV_GPU_ARCH_INFO size");
_Static_assert(sizeof(NV_GET_SLEEP_STATUS_PARAMS) == 136, "sleep status size");
_Static_assert(offsetof(NV_GET_SLEEP_STATUS_PARAMS, version) == 0, "version offset");
_Static_assert(offsetof(NV_GET_SLEEP_STATUS_PARAMS, bLowLatencyMode) == 4, "low latency offset");
_Static_assert(offsetof(NV_GET_SLEEP_STATUS_PARAMS, bFsVrr) == 5, "VRR offset");
_Static_assert(offsetof(NV_GET_SLEEP_STATUS_PARAMS, bCplVsyncOn) == 6, "vsync offset");
_Static_assert(offsetof(NV_GET_SLEEP_STATUS_PARAMS, sleepIntervalUs) == 8, "interval offset");
_Static_assert(offsetof(NV_GET_SLEEP_STATUS_PARAMS, bUseGameSleep) == 12, "game sleep offset");
_Static_assert(offsetof(NV_GET_SLEEP_STATUS_PARAMS, rsvd) == 13, "reserved offset");

/* Reference-counted init state: each successful Initialize pairs with
 * one Unload; EnumPhysicalGPUs requires a positive count. */
static _Atomic int nvapi_init_count;
static int nvapi_gpu;
static int nvapi_logical_gpu;
static _Atomic unsigned nvapi_unknown_count;
static _Atomic uint8_t g_low_latency_mode;
static _Atomic uint8_t g_low_latency_boost;
static _Atomic uint32_t g_min_interval_us;
struct nvapi_frame_report {
   uint64_t frame_id;
   uint64_t input_sample, simulation_start, simulation_end;
   uint64_t render_start, render_end, present_start, present_end;
   uint8_t reserved[176];
};
_Static_assert(sizeof(struct nvapi_frame_report) == 240, "latency report size");
static struct nvapi_frame_report g_marker_frames[64];
static bool g_marker_valid[64];
static struct nvapi_frame_report g_completed_frames[64];
static bool g_completed_valid[64];
static atomic_flag g_marker_lock = ATOMIC_FLAG_INIT;
#if !defined(_WIN32)
static _Atomic uint64_t g_test_timestamp;
#endif

static int
nvapi_active(void)
{
   return npt_ngx_visible_for_process() ? 1 : 0;
}

static NvAPI_Status
NvAPI_Initialize(void)
{
   if (!nvapi_active())
      return NVAPI_ERROR;
#if defined(_WIN32) && (defined(__x86_64__) || defined(_M_X64))
   HMODULE dxgi = LoadLibraryW(L"dxgi.dll");
   if (dxgi) {
      void (WINAPI *refresh)(void) = (void (WINAPI *)(void))(void *)
         GetProcAddress(dxgi, "brinewell_dxgi_refresh_hags_hooks");
      if (refresh) refresh();
      FreeLibrary(dxgi);
   }
#endif
   while (atomic_flag_test_and_set_explicit(&g_marker_lock, memory_order_acquire)) {}
   atomic_fetch_add_explicit(&nvapi_init_count, 1, memory_order_acq_rel);
   atomic_flag_clear_explicit(&g_marker_lock, memory_order_release);
   return NVAPI_OK;
}

static NvAPI_Status
NvAPI_Unload(void)
{
   while (atomic_flag_test_and_set_explicit(&g_marker_lock, memory_order_acquire)) {}
   int cur = atomic_load_explicit(&nvapi_init_count, memory_order_acquire);
   if (cur <= 0) {
      atomic_flag_clear_explicit(&g_marker_lock, memory_order_release);
      return NVAPI_API_NOT_INITIALIZED;
   }
   atomic_store_explicit(&nvapi_init_count, cur - 1, memory_order_release);
   if (cur == 1) {
      memset(g_marker_frames, 0, sizeof(g_marker_frames));
      memset(g_marker_valid, 0, sizeof(g_marker_valid));
      memset(g_completed_frames, 0, sizeof(g_completed_frames));
      memset(g_completed_valid, 0, sizeof(g_completed_valid));
      atomic_store(&g_low_latency_mode, 0);
      atomic_store(&g_low_latency_boost, 0);
      atomic_store(&g_min_interval_us, 0);
   }
   atomic_flag_clear_explicit(&g_marker_lock, memory_order_release);
   return NVAPI_OK;
}

static NvAPI_Status
NvAPI_SYS_GetDriverAndBranchVersion(NvU32 *pDriverVersion,
                                    NvAPI_ShortString szBuildBranchString)
{
   if (!pDriverVersion || !szBuildBranchString)
      return NVAPI_INVALID_ARGUMENT;
   *pDriverVersion = 57000;
   memset(szBuildBranchString, 0, sizeof(NvAPI_ShortString));
   memcpy(szBuildBranchString, "r570_00", sizeof("r570_00") - 1);
   return NVAPI_OK;
}

static NvAPI_Status
NvAPI_GetInterfaceVersionString(NvAPI_ShortString szDesc)
{
   static const char version[] =
      "NVAPI Open Source Interface (Brinewell-NVAPI)";
   if (!szDesc)
      return NVAPI_INVALID_ARGUMENT;
   memset(szDesc, 0, sizeof(NvAPI_ShortString));
   memcpy(szDesc, version, sizeof(version) - 1);
   return NVAPI_OK;
}

static NvAPI_Status
NvAPI_GetErrorMessage(NvAPI_Status status, NvAPI_ShortString szDesc)
{
   const char *text;
   switch (status) {
   case NVAPI_OK:
      text = "NVAPI_OK";
      break;
   case NVAPI_INVALID_ARGUMENT:
      text = "NVAPI_INVALID_ARGUMENT";
      break;
   case NVAPI_API_NOT_INITIALIZED:
      text = "NVAPI_API_NOT_INITIALIZED";
      break;
   case NVAPI_INCOMPATIBLE_STRUCT_VERSION:
      text = "NVAPI_INCOMPATIBLE_STRUCT_VERSION";
      break;
   default:
      text = "NVAPI_ERROR";
      break;
   }
   if (!szDesc)
      return NVAPI_INVALID_ARGUMENT;
   memset(szDesc, 0, sizeof(NvAPI_ShortString));
   memcpy(szDesc, text, strlen(text));
   return NVAPI_OK;
}

static NvAPI_Status
NvAPI_EnumPhysicalGPUs(NvPhysicalGpuHandle nvGPUHandle[64],
                       NvU32 *pGpuCount)
{
   if (!nvGPUHandle || !pGpuCount)
      return NVAPI_INVALID_ARGUMENT;
   if (atomic_load_explicit(&nvapi_init_count, memory_order_acquire) <= 0)
      return NVAPI_API_NOT_INITIALIZED;
   nvGPUHandle[0] = (NvPhysicalGpuHandle)&nvapi_gpu;
   *pGpuCount = 1;
   return NVAPI_OK;
}

static NvAPI_Status
NvAPI_EnumLogicalGPUs(void **handles, NvU32 *count)
{
   if (!handles || !count) return NVAPI_INVALID_ARGUMENT;
   if (atomic_load_explicit(&nvapi_init_count, memory_order_acquire) <= 0)
      return NVAPI_API_NOT_INITIALIZED;
   handles[0] = &nvapi_logical_gpu;
   *count = 1;
   return NVAPI_OK;
}

static NvAPI_Status
nvapi_check_gpu(NvPhysicalGpuHandle gpu)
{
   if (atomic_load_explicit(&nvapi_init_count, memory_order_acquire) <= 0)
      return NVAPI_API_NOT_INITIALIZED;
   if (gpu != &nvapi_gpu)
      return NVAPI_INVALID_ARGUMENT;
   return NVAPI_OK;
}

static NvAPI_Status
NvAPI_GPU_GetArchInfo(NvPhysicalGpuHandle gpu, NV_GPU_ARCH_INFO *info)
{
   NvAPI_Status status = nvapi_check_gpu(gpu);
   if (status != NVAPI_OK)
      return status;
   if (!info)
      return NVAPI_INVALID_ARGUMENT;
   if (info->version != 0x10010 && info->version != 0x20010)
      return NVAPI_INCOMPATIBLE_STRUCT_VERSION;
   info->architecture = 0x190;
   info->implementation = 0x7;
   info->revision = 0x11;
   return NVAPI_OK;
}

static NvAPI_Status
NvAPI_GetLogicalGPUFromPhysicalGPU(NvPhysicalGpuHandle gpu, void **logical)
{
   NvAPI_Status status = nvapi_check_gpu(gpu);
   if (status != NVAPI_OK)
      return status;
   if (!logical)
      return NVAPI_INVALID_ARGUMENT;
   *logical = &nvapi_logical_gpu;
   return NVAPI_OK;
}

static NvAPI_Status
NvAPI_GPU_GetAdapterIdFromPhysicalGpu(NvPhysicalGpuHandle gpu, void *adapter_id)
{
   NvAPI_Status status = nvapi_check_gpu(gpu);
   if (status != NVAPI_OK)
      return status;
   if (!adapter_id)
      return NVAPI_INVALID_ARGUMENT;
#if defined(_WIN32) || defined(NPT_NGX_TEST_HOOKS)
   static _Atomic int cache_state;
   static uint32_t luid[2];
   for (;;) {
      int state = atomic_load_explicit(&cache_state, memory_order_acquire);
      if (state == 2)
         break;
      if (state == 0 && atomic_compare_exchange_strong_explicit(
             &cache_state, &state, 1, memory_order_acq_rel, memory_order_acquire)) {
         int ok = 0;
#if defined(_WIN32)
         HMODULE dxgi = LoadLibraryA("dxgi.dll");
         if (dxgi) {
            typedef HRESULT (WINAPI *create_factory_fn)(REFIID, void **);
            create_factory_fn create_factory = (create_factory_fn)(void *)
               GetProcAddress(dxgi, "CreateDXGIFactory1");
            static const GUID iid_factory1 =
               {0x770aae78, 0xf26f, 0x4dba, {0xa8, 0x29, 0x25, 0x3c, 0x83, 0xd1, 0xb3, 0x87}};
            IDXGIFactory1 *factory = NULL;
            if (create_factory && SUCCEEDED(create_factory(&iid_factory1, (void **)&factory))) {
               IDXGIAdapter1 *adapter = NULL;
               if (SUCCEEDED(IDXGIFactory1_EnumAdapters1(factory, 0, &adapter))) {
                  DXGI_ADAPTER_DESC1 desc;
                  if (SUCCEEDED(IDXGIAdapter1_GetDesc1(adapter, &desc))) {
                     memcpy(luid, &desc.AdapterLuid, sizeof(luid));
                     ok = 1;
                  }
                  IDXGIAdapter1_Release(adapter);
               }
               IDXGIFactory1_Release(factory);
            }
            FreeLibrary(dxgi);
         }
#else
         extern int npt_nvapi_test_get_luid(uint32_t out[2]);
         ok = npt_nvapi_test_get_luid(luid);
#endif
         atomic_store_explicit(&cache_state, ok ? 2 : 0, memory_order_release);
         if (!ok)
            return NVAPI_ERROR;
         break;
      }
   }
   memcpy(adapter_id, luid, sizeof(luid));
#else
   const uint32_t luid[2] = { 1, 0 };
   memcpy(adapter_id, luid, sizeof(luid));
#endif
   return NVAPI_OK;
}

static NvAPI_Status
NvAPI_GPU_GetLogicalGpuInfo(void *logical, NV_LOGICAL_GPU_DATA *data)
{
   if (atomic_load_explicit(&nvapi_init_count, memory_order_acquire) <= 0)
      return NVAPI_API_NOT_INITIALIZED;
   if (!data || logical != &nvapi_logical_gpu) return NVAPI_INVALID_ARGUMENT;
   if (data->version != (0x10000u | sizeof(*data)))
      return NVAPI_INCOMPATIBLE_STRUCT_VERSION;
   if (data->pOSAdapterId) {
      NvAPI_Status status = NvAPI_GPU_GetAdapterIdFromPhysicalGpu(&nvapi_gpu, data->pOSAdapterId);
      if (status != NVAPI_OK) return status;
   }
   data->physicalGpuCount = 1;
   data->physicalGpuHandles[0] = &nvapi_gpu;
   return NVAPI_OK;
}

static NvAPI_Status
NvAPI_GPU_GetFullName(NvPhysicalGpuHandle gpu, NvAPI_ShortString name)
{
   NvAPI_Status status = nvapi_check_gpu(gpu);
   if (status != NVAPI_OK)
      return status;
   if (!name)
      return NVAPI_INVALID_ARGUMENT;
   memset(name, 0, sizeof(NvAPI_ShortString));
   memcpy(name, "NVIDIA GeForce RTX 4060", sizeof("NVIDIA GeForce RTX 4060"));
   return NVAPI_OK;
}

static NvAPI_Status
NvAPI_GPU_GetPCIIdentifiers(NvPhysicalGpuHandle gpu, NvU32 *device,
                            NvU32 *subsystem, NvU32 *revision, NvU32 *ext_device)
{
   NvAPI_Status status = nvapi_check_gpu(gpu);
   if (status != NVAPI_OK)
      return status;
   if (!device || !subsystem || !revision || !ext_device)
      return NVAPI_INVALID_ARGUMENT;
   *device = (0x2882u << 16) | 0x10deu;
   *subsystem = 0;
   *revision = 0xa1;
   *ext_device = 0x2882;
   return NVAPI_OK;
}

static NvAPI_Status
nvapi_check_device(void *dev)
{
   if (atomic_load_explicit(&nvapi_init_count, memory_order_acquire) <= 0)
      return NVAPI_API_NOT_INITIALIZED;
   return dev ? NVAPI_OK : NVAPI_INVALID_ARGUMENT;
}

static NvAPI_Status
NvAPI_D3D_SetSleepMode(void *dev, const void *params)
{
   NvAPI_Status status = nvapi_check_device(dev);
   if (status != NVAPI_OK) return status;
   if (!params) return NVAPI_INVALID_ARGUMENT;
   const uint8_t *p = params;
   uint32_t version, interval;
   memcpy(&version, p, 4);
   if (version != 0x1002c && version != 0x10030)
      return NVAPI_INCOMPATIBLE_STRUCT_VERSION;
   memcpy(&interval, p + 8, 4);
   atomic_store(&g_low_latency_mode, p[4]);
   atomic_store(&g_low_latency_boost, p[5]);
   atomic_store(&g_min_interval_us, interval);
   return NVAPI_OK;
}

static NvAPI_Status
NvAPI_D3D_GetSleepStatus(void *dev, NV_GET_SLEEP_STATUS_PARAMS *params)
{
   NvAPI_Status status = nvapi_check_device(dev);
   if (status != NVAPI_OK) return status;
   if (!params) return NVAPI_INVALID_ARGUMENT;
   if (params->version != 0x10084 && params->version != 0x10088)
      return NVAPI_INCOMPATIBLE_STRUCT_VERSION;
   memset((uint8_t *)params + 4, 0, (params->version & 0xffffu) - 4);
   params->bLowLatencyMode = atomic_load(&g_low_latency_mode);
   params->sleepIntervalUs = atomic_load(&g_min_interval_us);
   return NVAPI_OK;
}

static NvAPI_Status
NvAPI_D3D_Sleep(void *dev)
{
   NvAPI_Status status = nvapi_check_device(dev);
   if (status != NVAPI_OK) return status;
   uint32_t interval = atomic_load(&g_min_interval_us);
   if (!atomic_load(&g_low_latency_mode) || !interval) return NVAPI_OK;
   if (interval > 100000) interval = 100000;
#if defined(_WIN32)
   static atomic_flag lock = ATOMIC_FLAG_INIT;
   static LONGLONG last;
   LARGE_INTEGER frequency, now;
   if (!QueryPerformanceFrequency(&frequency) || frequency.QuadPart <= 0 ||
       !QueryPerformanceCounter(&now)) return NVAPI_OK;
   while (atomic_flag_test_and_set_explicit(&lock, memory_order_acquire)) Sleep(0);
   LONGLONG ticks = (frequency.QuadPart / 1000000) * interval +
      ((frequency.QuadPart % 1000000) * interval + 999999) / 1000000;
   while (last && now.QuadPart >= last && now.QuadPart - last < ticks) {
      LONGLONG remaining = ticks - (now.QuadPart - last);
      DWORD ms = (DWORD)((remaining * 1000) / frequency.QuadPart);
      Sleep(ms ? ms : 1);
      if (!QueryPerformanceCounter(&now)) { last = 0; break; }
   }
   last = now.QuadPart;
   atomic_flag_clear_explicit(&lock, memory_order_release);
#else
   (void)interval;
#endif
   return NVAPI_OK;
}

static NvAPI_Status
NvAPI_D3D_GetLatency(void *dev, void *params)
{
   NvAPI_Status status = nvapi_check_device(dev);
   if (status != NVAPI_OK) return status;
   if (!params) return NVAPI_INVALID_ARGUMENT;
   uint32_t version;
   memcpy(&version, params, 4);
   if (version != 0x13c28) return NVAPI_INCOMPATIBLE_STRUCT_VERSION;
   memset((uint8_t *)params + 4, 0, (version & 0xffffu) - 4);
   struct nvapi_frame_report reports[64];
   unsigned count = 0;
   while (atomic_flag_test_and_set_explicit(&g_marker_lock, memory_order_acquire)) {}
   for (unsigned i = 0; i < 64; ++i) {
      if (!g_completed_valid[i]) continue;
      unsigned pos = count++;
      while (pos && reports[pos - 1].frame_id > g_completed_frames[i].frame_id) {
         reports[pos] = reports[pos - 1];
         --pos;
      }
      reports[pos] = g_completed_frames[i];
   }
   atomic_flag_clear_explicit(&g_marker_lock, memory_order_release);
   if (count == 64)
      memcpy((uint8_t *)params + 8,
          reports, count * sizeof(reports[0]));
   return NVAPI_OK;
}

static NvAPI_Status
NvAPI_D3D_SetLatencyMarker(void *dev, const void *params)
{
   NvAPI_Status status = nvapi_check_device(dev);
   if (status != NVAPI_OK) return status;
   if (!params) return NVAPI_INVALID_ARGUMENT;
   uint32_t version, type;
   uint64_t frame;
   memcpy(&version, params, 4);
   if (version != 0x10058) return NVAPI_INCOMPATIBLE_STRUCT_VERSION;
   memcpy(&type, (const uint8_t *)params + 16, 4);
   memcpy(&frame, (const uint8_t *)params + 8, 8);
   if (type <= 12) {
      uint64_t timestamp;
#if defined(_WIN32)
      LARGE_INTEGER counter, frequency;
      if (!QueryPerformanceCounter(&counter) || !QueryPerformanceFrequency(&frequency) ||
          frequency.QuadPart <= 0)
         return NVAPI_OK;
      timestamp = (uint64_t)(counter.QuadPart / frequency.QuadPart) * 1000000u +
         (uint64_t)(counter.QuadPart % frequency.QuadPart) * 1000000u / frequency.QuadPart;
#else
      timestamp = atomic_fetch_add(&g_test_timestamp, 1) + 1;
#endif
      unsigned i = (unsigned)(frame % 64);
      while (atomic_flag_test_and_set_explicit(&g_marker_lock, memory_order_acquire)) {}
      if (atomic_load_explicit(&nvapi_init_count, memory_order_acquire) <= 0) {
         atomic_flag_clear_explicit(&g_marker_lock, memory_order_release);
         return NVAPI_API_NOT_INITIALIZED;
      }
      struct nvapi_frame_report *report = &g_marker_frames[i];
      if (!g_marker_valid[i] || report->frame_id != frame) {
         memset(report, 0, sizeof(*report));
         report->frame_id = frame;
         g_marker_valid[i] = true;
      }
      switch (type) {
      case 0: report->simulation_start = timestamp; break;
      case 1: report->simulation_end = timestamp; break;
      case 2: report->render_start = timestamp; break;
      case 3: report->render_end = timestamp; break;
      case 4: report->present_start = timestamp; break;
      case 5: report->present_end = timestamp; break;
      case 6: report->input_sample = timestamp; break;
      }
      unsigned slot = 64, oldest = 64;
      for (unsigned j = 0; j < 64; ++j) {
         if (g_completed_valid[j] && g_completed_frames[j].frame_id == frame) {
            slot = j;
            break;
         }
         if (!g_completed_valid[j]) {
            if (slot == 64) slot = j;
         } else if (oldest == 64 || g_completed_frames[j].frame_id < g_completed_frames[oldest].frame_id) {
            oldest = j;
         }
      }
      if (report->present_end || (!report->present_start && report->render_end)) {
         if (slot == 64 && oldest != 64 && g_completed_frames[oldest].frame_id < frame)
            slot = oldest;
         if (slot != 64) {
            g_completed_frames[slot] = *report;
            g_completed_valid[slot] = true;
         }
      } else if (slot != 64 && g_completed_valid[slot] &&
                 g_completed_frames[slot].frame_id == frame) {
         g_completed_valid[slot] = false;
      }
      atomic_flag_clear_explicit(&g_marker_lock, memory_order_release);
   }
   return NVAPI_OK;
}

static NvAPI_Status
NvAPI_D3D12_SetAsyncFrameMarker(void *queue, const void *params)
{
   NvAPI_Status status = nvapi_check_device(queue);
   if (status != NVAPI_OK) return status;
   if (!params) return NVAPI_INVALID_ARGUMENT;
   uint32_t version;
   memcpy(&version, params, 4);
   return version == 0x10058 || version == 0x10060 ? NVAPI_OK :
      NVAPI_INCOMPATIBLE_STRUCT_VERSION;
}

static NvAPI_Status
NvAPI_D3D12_SetCreateCommandQueueLowLatencyHint(void *dev)
{
   return dev ? NVAPI_OK : NVAPI_INVALID_ARGUMENT;
}

static NvAPI_Status
NvAPI_D3D12_NotifyOutOfBandCommandQueue(void *queue, NvU32 type)
{
   NvAPI_Status status = nvapi_check_device(queue);
   if (status != NVAPI_OK) return status;
   return type <= 4 ? NVAPI_OK : NVAPI_INVALID_ARGUMENT;
}

static NvAPI_Status
NvAPI_D3D12_QueryCpuVisibleVidmem(void *dev, uint64_t *total, uint64_t *free_bytes)
{
   if (!dev || !total) return NVAPI_INVALID_ARGUMENT;
   *total = 8ull * 1024 * 1024 * 1024;
   if (free_bytes) *free_bytes = 6ull * 1024 * 1024 * 1024;
   return NVAPI_OK;
}

static NvAPI_Status
NvAPI_D3D12_IsNvShaderExtnOpCodeSupported(void *dev, NvU32 opcode, bool *supported)
{
   (void)opcode;
   if (!dev || !supported) return NVAPI_INVALID_ARGUMENT;
   *supported = false;
   return NVAPI_OK;
}

void *nvapi_QueryInterface(NvU32 id);

void *
nvapi_QueryInterface(NvU32 id)
{
   switch (id) {
   case 0x0150e828:
      return (void *)&NvAPI_Initialize;
   case 0xd22bdd7e:
      return (void *)&NvAPI_Unload;
   case 0x2926aaad:
      return (void *)&NvAPI_SYS_GetDriverAndBranchVersion;
   case 0x01053fa5:
      return (void *)&NvAPI_GetInterfaceVersionString;
   case 0x6c2d048c:
      return (void *)&NvAPI_GetErrorMessage;
   case 0x48b3ea59: return (void *)&NvAPI_EnumLogicalGPUs;
   case 0x842b066e: return (void *)&NvAPI_GPU_GetLogicalGpuInfo;
   case 0xe5ac921f:
      return (void *)&NvAPI_EnumPhysicalGPUs;
   case 0xd8265d24:
      return (void *)&NvAPI_GPU_GetArchInfo;
   case 0xadd604d1:
      return (void *)&NvAPI_GetLogicalGPUFromPhysicalGPU;
   case 0x0ff07fde:
      return (void *)&NvAPI_GPU_GetAdapterIdFromPhysicalGpu;
   case 0xceee8e9f:
      return (void *)&NvAPI_GPU_GetFullName;
   case 0x2ddfb66e:
      return (void *)&NvAPI_GPU_GetPCIIdentifiers;
   case 0xac1ca9e0: return (void *)&NvAPI_D3D_SetSleepMode;
   case 0x852cd1d2: return (void *)&NvAPI_D3D_Sleep;
   case 0x1a587f9c: return (void *)&NvAPI_D3D_GetLatency;
   case 0xd9984c05: return (void *)&NvAPI_D3D_SetLatencyMarker;
   case 0x13c98f73: return (void *)&NvAPI_D3D12_SetAsyncFrameMarker;
   case 0x548c224f: return (void *)&NvAPI_D3D12_SetCreateCommandQueueLowLatencyHint;
   case 0x03d6e8cb: return (void *)&NvAPI_D3D12_NotifyOutOfBandCommandQueue;
   case 0x3dfacec8: return (void *)&NvAPI_D3D12_IsNvShaderExtnOpCodeSupported;
   case 0x26322bc3: return (void *)&NvAPI_D3D12_QueryCpuVisibleVidmem;
   case 0xaef96ca1:
      return (void *)&NvAPI_D3D_GetSleepStatus;
   default: {
      const char *debug = getenv("NPT_DEBUG");
      const char *ngx_debug = getenv("BRINEWELL_NGX_DEBUG");
      if ((debug && strstr(debug, "ngx")) || (ngx_debug && *ngx_debug)) {
         if (atomic_fetch_add_explicit(&nvapi_unknown_count, 1, memory_order_relaxed) < 256) {
            char message[64];
            snprintf(message, sizeof(message), "nvapi64: unknown QueryInterface id=0x%08x\n", id);
#if defined(_WIN32)
            OutputDebugStringA(message);
#else
            fputs(message, stderr);
#endif
         }
      }
      return NULL;
   }
   }
}
