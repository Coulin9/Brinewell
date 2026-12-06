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

static int
nvapi_query_local_vidmem(uint64_t *out_budget, uint64_t *out_usage)
{
#if defined(_WIN32)
   int ok = 0;
   HMODULE dxgi = LoadLibraryA("dxgi.dll");
   if (dxgi) {
      typedef HRESULT (WINAPI *create_factory_fn)(REFIID, void **);
      typedef HRESULT (WINAPI *qi_fn)(void *, REFIID, void **);
      typedef ULONG (WINAPI *release_fn)(void *);
      typedef struct {
         uint64_t budget;
         uint64_t current_usage;
         uint64_t available_for_reservation;
         uint64_t current_reservation;
      } nvapi_dxgi_mem_info;
      typedef HRESULT (WINAPI *query_mem_fn)(void *, UINT, UINT, nvapi_dxgi_mem_info *);
      static const GUID iid_factory1 =
         {0x770aae78, 0xf26f, 0x4dba, {0xa8, 0x29, 0x25, 0x3c, 0x83, 0xd1, 0xb3, 0x87}};
      static const GUID iid_adapter3 =
         {0x645967a4, 0x1392, 0x4310, {0xa7, 0x98, 0x80, 0x53, 0xce, 0x3e, 0x93, 0xfd}};
      create_factory_fn create_factory = (create_factory_fn)(void *)
         GetProcAddress(dxgi, "CreateDXGIFactory1");
      IDXGIFactory1 *factory = NULL;
      if (create_factory && SUCCEEDED(create_factory(&iid_factory1, (void **)&factory))) {
         IDXGIAdapter1 *adapter = NULL;
         if (SUCCEEDED(IDXGIFactory1_EnumAdapters1(factory, 0, &adapter))) {
            void **avt = *(void ***)adapter;
            void *adapter3 = NULL;
            if (SUCCEEDED(((qi_fn)avt[0])(adapter, &iid_adapter3, &adapter3)) && adapter3) {
               void **a3vt = *(void ***)adapter3;
               nvapi_dxgi_mem_info info;
               memset(&info, 0, sizeof(info));
               /* IDXGIAdapter3::QueryVideoMemoryInfo is vtable slot 14; segment 0 is LOCAL. */
               if (SUCCEEDED(((query_mem_fn)a3vt[14])(adapter3, 0, 0, &info)) && info.budget > 0) {
                  *out_budget = info.budget;
                  *out_usage = info.current_usage;
                  ok = 1;
               }
               ((release_fn)a3vt[2])(adapter3);
            }
            IDXGIAdapter1_Release(adapter);
         }
         IDXGIFactory1_Release(factory);
      }
      FreeLibrary(dxgi);
   }
   return ok;
#else
   extern int npt_nvapi_test_query_vidmem(uint64_t *budget, uint64_t *usage);
   return npt_nvapi_test_query_vidmem(out_budget, out_usage);
#endif
}

static NvAPI_Status
NvAPI_D3D12_QueryCpuVisibleVidmem(void *dev, uint64_t *total, uint64_t *free_bytes)
{
   if (!dev || !total) return NVAPI_INVALID_ARGUMENT;
   uint64_t budget = 0, usage = 0;
   if (nvapi_query_local_vidmem(&budget, &usage) && budget > 0) {
      *total = budget;
      if (free_bytes)
         *free_bytes = budget > usage ? (budget - usage) : 0;
      return NVAPI_OK;
   }
   *total = 8ull * 1024 * 1024 * 1024;
   if (free_bytes) *free_bytes = 6ull * 1024 * 1024 * 1024;
   return NVAPI_OK;
}

static NvAPI_Status
NvAPI_D3D12_IsNvShaderExtnOpCodeSupported(void *dev, NvU32 opcode, bool *supported)
{
   const char *debug = getenv("NPT_DEBUG");
   const char *ngx_debug = getenv("BRINEWELL_NGX_DEBUG");
   if ((debug && strstr(debug, "ngx")) || (ngx_debug && *ngx_debug)) {
      char message[96];
      snprintf(message, sizeof(message), "nvapi64: IsNvShaderExtnOpCodeSupported opcode=0x%08x\n", opcode);
#if defined(_WIN32)
      OutputDebugStringA(message);
#else
      fputs(message, stderr);
#endif
   }
   if (!dev || !supported) return NVAPI_INVALID_ARGUMENT;
   *supported = false;
   return NVAPI_OK;
}


/* Minimal DXR ABI, kept independent of the Windows D3D12 headers. */
#ifdef _WIN32
#define NVAPI_STDCALL __stdcall
#else
#define NVAPI_STDCALL
#endif

typedef struct { uint32_t a; uint16_t b, c; uint8_t d[8]; } nvapi_guid;
typedef struct { uint64_t start, stride; } nvapi_gpu_address_stride;
typedef struct {
   uint64_t transform;
   uint32_t index_format, vertex_format, index_count, vertex_count;
   uint64_t index_buffer;
   nvapi_gpu_address_stride vertex_buffer;
} nvapi_d3d12_rt_geom_triangles_desc;
typedef struct { uint64_t count; nvapi_gpu_address_stride aabbs; } nvapi_d3d12_rt_geom_aabbs_desc;
typedef struct {
   uint32_t type, flags;
   union { nvapi_d3d12_rt_geom_triangles_desc triangles; nvapi_d3d12_rt_geom_aabbs_desc aabbs; };
} nvapi_d3d12_rt_geom_desc;
typedef struct {
   uint32_t type, flags, num_descs, descs_layout;
   union { uint64_t instance_descs; const nvapi_d3d12_rt_geom_desc *geometry_descs; };
} nvapi_d3d12_build_rt_as_inputs;
typedef struct {
   uint64_t dest;
   nvapi_d3d12_build_rt_as_inputs inputs;
   uint64_t source, scratch;
} nvapi_d3d12_build_rt_as_desc;
typedef struct {
   uint32_t type, flags, num_descs, descs_layout, geometry_stride;
   union { uint64_t instance_descs; const void *geometry_descs; const void *const *geometry_ptrs; };
} nvapi_d3d12_build_rt_as_inputs_ex;
typedef struct {
   uint64_t dest;
   nvapi_d3d12_build_rt_as_inputs_ex inputs;
   uint64_t source, scratch;
} nvapi_d3d12_build_rt_as_desc_ex;
typedef struct { uint64_t result, scratch, update_scratch; } nvapi_rt_prebuild_info;
typedef struct { uint32_t version; const nvapi_d3d12_build_rt_as_inputs_ex *desc; nvapi_rt_prebuild_info *info; } nvapi_rt_prebuild_params;
typedef struct { uint32_t version; const nvapi_d3d12_build_rt_as_desc_ex *desc; uint32_t count; const void *postbuild; } nvapi_rt_build_params;
#define NVAPI_RT_PREBUILD_VER (0x10000u | sizeof(nvapi_rt_prebuild_params))
#define NVAPI_RT_BUILD_VER (0x10000u | sizeof(nvapi_rt_build_params))
_Static_assert(sizeof(void *) == 8, "DXR requires 64-bit pointers");
_Static_assert(sizeof(nvapi_d3d12_rt_geom_triangles_desc) == 48, "triangles ABI");
_Static_assert(sizeof(nvapi_d3d12_rt_geom_aabbs_desc) == 24, "AABBs ABI");
_Static_assert(sizeof(nvapi_d3d12_rt_geom_desc) == 56, "geometry ABI");
_Static_assert(offsetof(nvapi_d3d12_rt_geom_desc, triangles) == 8, "geometry union ABI");
_Static_assert(sizeof(nvapi_d3d12_build_rt_as_inputs) == 24, "inputs ABI");
_Static_assert(sizeof(nvapi_d3d12_build_rt_as_desc) == 48, "build ABI");
_Static_assert(sizeof(nvapi_d3d12_build_rt_as_inputs_ex) == 32, "extended inputs ABI");
_Static_assert(offsetof(nvapi_d3d12_build_rt_as_inputs_ex, instance_descs) == 24, "extended union ABI");
_Static_assert(sizeof(nvapi_d3d12_build_rt_as_desc_ex) == 56, "extended build ABI");
_Static_assert(NVAPI_RT_PREBUILD_VER == 0x10018u, "prebuild version ABI");
_Static_assert(NVAPI_RT_BUILD_VER == 0x10020u, "build version ABI");

static const nvapi_guid nvapi_iid_device5 = {0x8b4f173b, 0x2fea, 0x4b80, {0x8f,0x58,0x43,0x07,0x19,0x1a,0xb9,0x5d}};
static const nvapi_guid nvapi_iid_cmd4 = {0x8754318e, 0xd3a9, 0x4541, {0x98,0xcf,0x64,0x5b,0x50,0xdc,0x48,0x74}};
typedef int32_t (NVAPI_STDCALL *nvapi_com_qi)(void *, const nvapi_guid *, void **);
typedef uint32_t (NVAPI_STDCALL *nvapi_com_release)(void *);
typedef void (NVAPI_STDCALL *nvapi_prebuild_fn)(void *, const nvapi_d3d12_build_rt_as_inputs *, nvapi_rt_prebuild_info *);
typedef void (NVAPI_STDCALL *nvapi_build_fn)(void *, const nvapi_d3d12_build_rt_as_desc *, uint32_t, const void *);
typedef void (NVAPI_STDCALL *nvapi_draw_indirect_fn)(void *, void *, NvU32);

static void **nvapi_vtable(void *object) { return *(void ***)object; }
static void nvapi_release(void *object) { ((nvapi_com_release)nvapi_vtable(object)[2])(object); }
static void *nvapi_query(void *object, const nvapi_guid *iid)
{
   void *out = NULL;
   int32_t hr = ((nvapi_com_qi)nvapi_vtable(object)[0])(object, iid, &out);
   return hr < 0 ? NULL : out;
}

static NvAPI_Status
nvapi_rt_convert(const nvapi_d3d12_build_rt_as_inputs_ex *in,
                 nvapi_d3d12_build_rt_as_inputs *out,
                 nvapi_d3d12_rt_geom_desc stack[16], nvapi_d3d12_rt_geom_desc **heap)
{
   memset(out, 0, sizeof(*out));
   *heap = NULL;
   if (in->type > 1) return NVAPI_INVALID_ARGUMENT;
   out->type = in->type;
   out->flags = in->flags & 0x3f;
   out->num_descs = in->num_descs;
   if (!in->type) {
      out->descs_layout = 0;
      out->instance_descs = in->instance_descs;
      return NVAPI_OK;
   }
   if (in->descs_layout > 1) return NVAPI_INVALID_ARGUMENT;
   if (!in->num_descs) return NVAPI_OK;
   if (!in->geometry_descs) return NVAPI_INVALID_ARGUMENT;
   if (!in->descs_layout && (in->geometry_stride < sizeof(*stack) ||
       (size_t)(in->num_descs - 1) > SIZE_MAX / in->geometry_stride))
      return NVAPI_INVALID_ARGUMENT;
   nvapi_d3d12_rt_geom_desc *geoms = stack;
   if (in->num_descs > 16) {
      size_t bytes = (size_t)in->num_descs * sizeof(*geoms);
      if (bytes / sizeof(*geoms) != in->num_descs) return NVAPI_ERROR;
      geoms = malloc(bytes);
      if (!geoms) return NVAPI_ERROR;
      *heap = geoms;
   }
   for (uint32_t i = 0; i < in->num_descs; ++i) {
      const void *src = in->descs_layout ? in->geometry_ptrs[i] :
         (const uint8_t *)in->geometry_descs + (size_t)i * in->geometry_stride;
      uint32_t type;
      if (!src) return NVAPI_INVALID_ARGUMENT;
      memcpy(&type, src, sizeof(type));
      if (type > 1) return NVAPI_INVALID_ARGUMENT;
      memset(&geoms[i], 0, sizeof(geoms[i]));
      memcpy(&geoms[i], src, type ? 8 + sizeof(geoms[i].aabbs) : sizeof(geoms[i]));
      geoms[i].flags &= 3;
   }
   out->geometry_descs = geoms;
   return NVAPI_OK;
}

static NvAPI_Status
NvAPI_D3D12_GetRaytracingCaps(void *device, uint32_t type, void *data, size_t size)
{
   if (!device || !data || size != sizeof(uint32_t) || type > 6) return NVAPI_INVALID_ARGUMENT;
   *(uint32_t *)data = 0;
   return NVAPI_OK;
}

static NvAPI_Status
NvAPI_D3D12_GetRaytracingAccelerationStructurePrebuildInfoEx(void *device, const nvapi_rt_prebuild_params *params)
{
   if (!device || !params) return NVAPI_INVALID_ARGUMENT;
   if (params->version != NVAPI_RT_PREBUILD_VER) return NVAPI_INCOMPATIBLE_STRUCT_VERSION;
   if (!params->desc || !params->info) return NVAPI_INVALID_ARGUMENT;
   void *dev5 = nvapi_query(device, &nvapi_iid_device5);
   if (!dev5) return NVAPI_ERROR;
   nvapi_d3d12_rt_geom_desc stack[16], *heap;
   nvapi_d3d12_build_rt_as_inputs inputs;
   NvAPI_Status status = nvapi_rt_convert(params->desc, &inputs, stack, &heap);
   if (status == NVAPI_OK) {
      memset(params->info, 0, sizeof(*params->info));
      ((nvapi_prebuild_fn)nvapi_vtable(dev5)[63])(dev5, &inputs, params->info);
   }
   free(heap);
   nvapi_release(dev5);
   return status;
}

static NvAPI_Status
NvAPI_D3D12_BuildRaytracingAccelerationStructureEx(void *command_list, const nvapi_rt_build_params *params)
{
   if (!command_list || !params) return NVAPI_INVALID_ARGUMENT;
   if (params->version != NVAPI_RT_BUILD_VER) return NVAPI_INCOMPATIBLE_STRUCT_VERSION;
   if (!params->desc || (params->count && !params->postbuild)) return NVAPI_INVALID_ARGUMENT;
   void *cmd4 = nvapi_query(command_list, &nvapi_iid_cmd4);
   if (!cmd4) return NVAPI_ERROR;
   nvapi_d3d12_rt_geom_desc stack[16], *heap;
   nvapi_d3d12_build_rt_as_desc desc = {0};
   NvAPI_Status status = nvapi_rt_convert(&params->desc->inputs, &desc.inputs, stack, &heap);
   if (status == NVAPI_OK) {
      desc.dest = params->desc->dest;
      desc.source = params->desc->source;
      desc.scratch = params->desc->scratch;
      ((nvapi_build_fn)nvapi_vtable(cmd4)[72])(cmd4, &desc, params->count, params->postbuild);
   }
   free(heap);
   nvapi_release(cmd4);
   return status;
}

static NvAPI_Status
nvapi_d3d11_multi_draw_indirect(void *context, NvU32 draw_count, void *buffer,
                                NvU32 offset, NvU32 stride, unsigned vtbl_slot)
{
   if (!context || !buffer)
      return NVAPI_INVALID_ARGUMENT;
   if (!draw_count)
      return NVAPI_OK;
   if (draw_count > 1 && stride > (UINT32_MAX - offset) / (draw_count - 1))
      return NVAPI_INVALID_ARGUMENT;
   nvapi_draw_indirect_fn draw = (nvapi_draw_indirect_fn)nvapi_vtable(context)[vtbl_slot];
   for (NvU32 i = 0; i < draw_count; ++i)
      draw(context, buffer, offset + i * stride);
   return NVAPI_OK;
}

static NvAPI_Status
NvAPI_D3D11_MultiDrawIndexedInstancedIndirect(void *pDevContext11, NvU32 drawCount,
                                              void *pBuffer, NvU32 alignedByteOffsetForArgs,
                                              NvU32 alignedByteStrideForArgs)
{
   /* ID3D11DeviceContext::DrawIndexedInstancedIndirect is vtable slot 39. */
   return nvapi_d3d11_multi_draw_indirect(pDevContext11, drawCount, pBuffer,
                                          alignedByteOffsetForArgs,
                                          alignedByteStrideForArgs, 39);
}

static NvAPI_Status
NvAPI_D3D11_MultiDrawInstancedIndirect(void *pDevContext11, NvU32 drawCount,
                                       void *pBuffer, NvU32 alignedByteOffsetForArgs,
                                       NvU32 alignedByteStrideForArgs)
{
   /* ID3D11DeviceContext::DrawInstancedIndirect is vtable slot 40. */
   return nvapi_d3d11_multi_draw_indirect(pDevContext11, drawCount, pBuffer,
                                          alignedByteOffsetForArgs,
                                          alignedByteStrideForArgs, 40);
}

static NvAPI_Status
NvAPI_D3D11_BeginUAVOverlap(void *pDeviceOrContext)
{
   if (!pDeviceOrContext)
      return NVAPI_INVALID_ARGUMENT;
   return NVAPI_OK;
}

static NvAPI_Status
NvAPI_D3D11_EndUAVOverlap(void *pDeviceOrContext)
{
   if (!pDeviceOrContext)
      return NVAPI_INVALID_ARGUMENT;
   return NVAPI_OK;
}

void *nvapi_QueryInterface(NvU32 id);

void *
nvapi_QueryInterface(NvU32 id)
{
   switch (id) {
   case 0x59e890f9: return (void *)&NvAPI_D3D11_MultiDrawIndexedInstancedIndirect;
   case 0xd4e26bbf: return (void *)&NvAPI_D3D11_MultiDrawInstancedIndirect;
   case 0x65b93ca8: return (void *)&NvAPI_D3D11_BeginUAVOverlap;
   case 0x2216a357: return (void *)&NvAPI_D3D11_EndUAVOverlap;
   case 0x85a6c2a0: return (void *)&NvAPI_D3D12_GetRaytracingCaps;
   case 0x8d025b77: return (void *)&NvAPI_D3D12_GetRaytracingAccelerationStructurePrebuildInfoEx;
   case 0xe24ead45: return (void *)&NvAPI_D3D12_BuildRaytracingAccelerationStructureEx;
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
