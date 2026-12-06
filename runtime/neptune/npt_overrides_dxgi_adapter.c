/*
 * Copyright 2026 Turing Software LLC
 * SPDX-License-Identifier: MIT
 *
 * IDXGIAdapter{,1..4} overrides.  Each tier's wrapper carries its own
 * vtbl since QI goes through npt_com_get_or_wrap with the wider IID.
 * EnumOutputs is overridden to return guest-fabricated IDXGIOutput
 * wrappers, one per local DRM connector (or one synthetic fallback when
 * no DRM is available).  All other adapter methods pass through to the
 * host -- the host DXGI is itself DXVK, which already supplies the
 * vendor-keyed UMD versions etc.
 */

#include "ngx/npt_ngx_visibility.h"

#include "npt_com.h"
#include "npt_display.h"
#include "npt_env.h"
#include "npt_ngx_bridge_v1.h"
#include "npt_overrides.h"
#include "npt_device.h"

#include "neptune-protocol/npt_protocol_client_idxgiadapter.h"
#include "neptune-protocol/npt_protocol_client_idxgioutput.h"
#include "neptune-protocol/npt_protocol_defs.h"
#include "neptune-protocol/npt_protocol_transport.h"

#if defined(__WINE__)
#include "nptunix/npt_unixlib.h"
#endif

#include <stdbool.h>
#include <stdatomic.h>
#include <stddef.h>
#if defined(_WIN32)
#include <windows.h>
#include <tlhelp32.h>
#endif
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef TRUE
#define TRUE  ((BOOL)1)
#endif
#ifndef FALSE
#define FALSE ((BOOL)0)
#endif

struct npt_adapter_aux {
   mtx_t lock;
   bool populated;
   struct npt_output_list outputs;
   /* NGX SR capability cache for the opt-in adapter identity:
    * 0 unknown, 1 positive, -1 negative. */
   int ngx_caps;
};

static void
adp_aux_destroy(void *p)
{
   struct npt_adapter_aux *aux = p;
   if (!aux)
      return;
   mtx_destroy(&aux->lock);
   free(aux);
}

static void
adp_aux_init(struct npt_com_base *com, struct npt_device *dev, uint64_t host_id)
{
   (void)dev; (void)host_id;
   struct npt_adapter_aux *aux = com->aux;
   mtx_init(&aux->lock, mtx_plain);
   com->aux_destroy = adp_aux_destroy;
}

static void
fill_synthetic_output(struct npt_output_info *o)
{
   memset(o, 0, sizeof(*o));
   snprintf(o->name, sizeof(o->name), "Synthetic-1");
   o->current_width  = 1920;
   o->current_height = 1080;
   o->num_modes      = 1;
   o->modes[0].width        = 1920;
   o->modes[0].height       = 1080;
   o->modes[0].refresh_num  = 60;
   o->modes[0].refresh_den  = 1;
   o->modes[0].bpp          = 32;
   o->modes[0].preferred    = true;
}

static void
fetch_output_list(struct npt_output_list *list)
{
   memset(list, 0, sizeof(*list));
#if defined(__WINE__)
   if (npt_unixlib_ensure_init() == 0) {
      struct npt_unix_enumerate_outputs_params p;
      memset(&p, 0, sizeof(p));
      p.expose_all_modes = NPT_DEBUG(EXPOSE_ALL_MODES) ? 1 : 0;
      npt_wine_unix_call(npt_unix_enumerate_outputs, &p);
      *list = p.list;
   }
#endif
   if (list->num_outputs == 0) {
      /* DXVK dmabuf-backend behavior: at least one synthetic output so
       * D3D mode-enumeration paths see something. */
      fill_synthetic_output(&list->outputs[0]);
      list->num_outputs = 1;
   }
}

static bool
adp_ensure_outputs(struct npt_adapter_aux *aux)
{
   mtx_lock(&aux->lock);
   if (!aux->populated) {
      fetch_output_list(&aux->outputs);
      aux->populated = true;
   }
   bool ok = aux->outputs.num_outputs > 0;
   mtx_unlock(&aux->lock);
   return ok;
}

static HRESULT NPT_STDMETHODCALLTYPE
adp_EnumOutputs_override(void *self, UINT Output, IDXGIOutput **ppOutput)
{
   if (!ppOutput)
      return NPT_E_POINTER;
   *ppOutput = NULL;

   struct npt_com_base *adp = self;
   struct npt_adapter_aux *aux = adp->aux;
   if (!aux || !adp_ensure_outputs(aux))
      return NPT_DXGI_ERROR_NOT_FOUND;
   if (Output >= aux->outputs.num_outputs)
      return NPT_DXGI_ERROR_NOT_FOUND;

   /* Synthetic id is unique per (parent adapter, connector index). */
   uint64_t out_id = npt_com_make_guest_id(
      NPT_GUEST_KIND_OUTPUT,
      (adp->base.id << 8) ^ Output);

   struct npt_device *dev = npt_com_self_device(self);
   void *wrapper = npt_com_get_or_wrap(dev, &NPT_IID_IDXGIOutput6,
                                       out_id, adp);
   if (!wrapper)
      return NPT_E_OUTOFMEMORY;

   npt_output_aux_populate(wrapper, Output, &aux->outputs.outputs[Output]);
   *ppOutput = (IDXGIOutput *)wrapper;
   return NPT_S_OK;
}

/* NGX SR opt-in adapter identity: when the process-side visibility
 * check passes and a QUERY_CAPS on this adapter is positive, GetDesc*
 * report a compatible NVIDIA identity so games enable NGX input paths.
 * Only Description/VendorId/DeviceId change; the LUID, memory numbers,
 * flags and enumeration order stay the host's.  The Caps result is
 * cached for the adapter's lifetime. */

/* x64 guest only; NPT_NGX_TEST_X64 lets the host unit test exercise the
 * same code path. */
#if defined(__x86_64__) || defined(_M_X64) || defined(NPT_NGX_TEST_X64)
#define NPT_NGX_SPOOF_ARCH_OK 1
#else
#define NPT_NGX_SPOOF_ARCH_OK 0
#endif

#if (defined(_WIN32) && NPT_NGX_SPOOF_ARCH_OK) || defined(NPT_NGX_TEST_HOOKS)
#define VIS_SYNTHETIC_ADAPTER 0x4e505401u
#if defined(_WIN32)
#define VIS_KMT_CALL WINAPI
#else
#define VIS_KMT_CALL
#endif
struct vis_kmt_adapterinfo { uint32_t adapter, luid_low; int32_t luid_high; uint32_t num_sources; int32_t precise_present; };
struct vis_kmt_enum2 { uint32_t count, pad; struct vis_kmt_adapterinfo *adapters; };
_Static_assert(sizeof(struct vis_kmt_adapterinfo) == 20, "KMT adapterinfo layout");
_Static_assert(sizeof(struct vis_kmt_enum2) == 16, "KMT enum2 layout");
struct vis_kmt_open { uint32_t luid_low; int32_t luid_high; uint32_t adapter; };
struct vis_kmt_close { uint32_t adapter; };
struct vis_kmt_query { uint32_t adapter, type; void *data; uint32_t size; };
_Static_assert(sizeof(struct vis_kmt_open) == 12, "KMT open layout");
_Static_assert(sizeof(struct vis_kmt_close) == 4, "KMT close layout");
_Static_assert(sizeof(struct vis_kmt_query) == 24, "KMT query layout");
typedef int32_t (VIS_KMT_CALL *vis_open_fn)(struct vis_kmt_open *);
typedef int32_t (VIS_KMT_CALL *vis_close_fn)(struct vis_kmt_close *);
typedef int32_t (VIS_KMT_CALL *vis_query_fn)(struct vis_kmt_query *);
static _Atomic uint64_t g_npt_luid;
static _Atomic int g_npt_luid_valid;
static atomic_flag g_kmt_lock = ATOMIC_FLAG_INIT;
static struct { uint32_t handle; bool synthetic; } g_kmt_handles[64];
static uint32_t g_kmt_sequence;

static bool
vis_track_handle(uint32_t handle, bool synthetic)
{
   if (!handle) return false;
   while (atomic_flag_test_and_set_explicit(&g_kmt_lock, memory_order_acquire)) {}
   int free_slot = -1;
   bool found = false;
   for (unsigned i = 0; i < 64; ++i) {
      if (g_kmt_handles[i].handle == handle) {
         found = !synthetic && !g_kmt_handles[i].synthetic;
         free_slot = -1;
         break;
      }
      if (!g_kmt_handles[i].handle && free_slot < 0) free_slot = (int)i;
   }
   if (free_slot >= 0) {
      g_kmt_handles[free_slot].handle = handle;
      g_kmt_handles[free_slot].synthetic = synthetic;
      found = true;
   }
   atomic_flag_clear_explicit(&g_kmt_lock, memory_order_release);
   return found;
}

static bool
vis_find_handle(uint32_t handle, bool remove, bool *synthetic)
{
   bool found = false;
   while (atomic_flag_test_and_set_explicit(&g_kmt_lock, memory_order_acquire)) {}
   for (unsigned i = 0; handle && i < 64; ++i) {
      if (g_kmt_handles[i].handle == handle) {
         if (synthetic) *synthetic = g_kmt_handles[i].synthetic;
         if (remove) g_kmt_handles[i].handle = 0;
         found = true;
         break;
      }
   }
   atomic_flag_clear_explicit(&g_kmt_lock, memory_order_release);
   return found;
}

static uint32_t
vis_new_synthetic(void)
{
   for (unsigned tries = 0; tries < 64; ++tries) {
      uint32_t seq = __atomic_fetch_add(&g_kmt_sequence, 1, __ATOMIC_RELAXED) & 0xffff;
      uint32_t handle = VIS_SYNTHETIC_ADAPTER + seq;
      if (!vis_find_handle(handle, false, NULL) && vis_track_handle(handle, true)) return handle;
   }
   return 0;
}
typedef int32_t (VIS_KMT_CALL *vis_enum2_fn)(struct vis_kmt_enum2 *);
static vis_enum2_fn vis_real_enum2;
static vis_open_fn vis_real_open;
static vis_close_fn vis_real_close;
static vis_query_fn vis_real_query;

#if defined(_WIN32)
static void
vis_lazy_luid(void)
{
   static _Thread_local bool querying;
   if (querying || atomic_load(&g_npt_luid_valid)) return;
   querying = true;
   HMODULE dxgi = LoadLibraryW(L"dxgi.dll");
   if (dxgi) {
      typedef HRESULT (WINAPI *create_fn)(const GUID *, void **);
      typedef ULONG (WINAPI *release_fn)(void *);
      typedef HRESULT (WINAPI *enum_fn)(void *, UINT, void **);
      typedef HRESULT (WINAPI *desc_fn)(void *, DXGI_ADAPTER_DESC1 *);
      static const GUID iid = {0x770aae78, 0xf26f, 0x4dba, {0xa8,0x29,0x25,0x3c,0x83,0xd1,0xb3,0x87}};
      create_fn create = (create_fn)(void *)GetProcAddress(dxgi, "CreateDXGIFactory1");
      void *factory = NULL;
      if (create && create(&iid, &factory) == NPT_S_OK && factory) {
         void **vt = *(void ***)factory;
         void *adapter = NULL;
         if (((enum_fn)vt[12])(factory, 0, &adapter) == NPT_S_OK && adapter) {
            void **avt = *(void ***)adapter;
            DXGI_ADAPTER_DESC1 desc;
            /* GetDesc1 itself caches only an NGX-capable adapter. */
            ((desc_fn)avt[10])(adapter, &desc);
            ((release_fn)avt[2])(adapter);
         }
         ((release_fn)vt[2])(factory);
      }
      FreeLibrary(dxgi);
   }
   querying = false;
}
#endif

static int32_t VIS_KMT_CALL
vis_kmt_enum2(struct vis_kmt_enum2 *p)
{
   if (!p) return (int32_t)0xc000000du;
   uint32_t cap = p->count;
   int32_t status;
   if (vis_real_enum2) status = vis_real_enum2(p);
   else { p->count = 0; status = 0; }
   if (status) return status;
#if defined(_WIN32)
   if (!atomic_load(&g_npt_luid_valid)) vis_lazy_luid();
#endif
   if (!atomic_load(&g_npt_luid_valid)) return 0;
   uint64_t luid = atomic_load(&g_npt_luid);
   if (!p->adapters) { ++p->count; return 0; }
   bool matched = false;
   for (uint32_t i = 0; i < p->count && i < cap; ++i) {
      if (p->adapters[i].luid_low == (uint32_t)luid &&
          (uint32_t)p->adapters[i].luid_high == (uint32_t)(luid >> 32)) {
         vis_track_handle(p->adapters[i].adapter, false);
         matched = true;
      }
   }
   if (!matched && p->count < cap) {
      uint32_t handle = vis_new_synthetic();
      if (handle)
         p->adapters[p->count++] = (struct vis_kmt_adapterinfo){
            handle, (uint32_t)luid, (int32_t)(luid >> 32), 1, 0 };
   }
   return 0;
}

static int32_t VIS_KMT_CALL
vis_kmt_open(struct vis_kmt_open *p)
{
#if defined(_WIN32)
   if (!atomic_load(&g_npt_luid_valid)) vis_lazy_luid();
#endif
   bool matches = p && (p->luid_low || p->luid_high) && atomic_load(&g_npt_luid_valid) &&
      atomic_load(&g_npt_luid) == ((uint64_t)(uint32_t)p->luid_high << 32 | p->luid_low);
   int32_t status = vis_real_open ? vis_real_open(p) : (int32_t)0xc00000bbu;
   if (!matches) return status;
   if (!status && p->adapter) {
      vis_track_handle(p->adapter, false);
      return status;
   }
   if (status) {
      uint32_t handle = vis_new_synthetic();
      if (handle) { p->adapter = handle; return 0; }
   }
   return status;
}

static int32_t VIS_KMT_CALL
vis_kmt_close(struct vis_kmt_close *p)
{
   bool synthetic = false;
   if (p && vis_find_handle(p->adapter, true, &synthetic) && synthetic) return 0;
   return vis_real_close ? vis_real_close(p) : (int32_t)0xc00000bbu;
}

static int32_t VIS_KMT_CALL
vis_kmt_query(struct vis_kmt_query *p)
{
   bool synthetic = false;
   bool tracked = p && atomic_load(&g_npt_luid_valid) &&
      vis_find_handle(p->adapter, false, &synthetic);
   if (tracked && (p->type == 70 || p->type == 13 || p->type == 31)) {
      uint32_t minimum = p->type == 31 ? 28u : 4u;
      if (!p->data || p->size < minimum) return (int32_t)0xc000000du;
      if (p->type == 70) {
         if (synthetic || !vis_real_query || vis_real_query(p))
            memset(p->data, 0, p->size);
         uint32_t caps;
         memcpy(&caps, p->data, sizeof(caps));
         caps |= 7u;
         memcpy(p->data, &caps, sizeof(caps));
      } else if (p->type == 13) {
         uint32_t version = 3000u;
         memcpy(p->data, &version, sizeof(version));
      } else {
         uint32_t index;
         memcpy(&index, p->data, sizeof(index));
         if (index) return vis_real_query ? vis_real_query(p) : (int32_t)0xc00000bbu;
         static const uint32_t ids[7] = {0, 0x10de, 0x2882, 0x10de, 0x2882, 0xa1, 0};
         memset(p->data, 0, p->size);
         memcpy(p->data, ids, sizeof(ids));
      }
#if defined(_WIN32)
      if (p->type == 70 || p->type == 31) {
         static _Atomic int logged70, logged31;
         _Atomic int *logged = p->type == 70 ? &logged70 : &logged31;
         const char *debug = getenv("NPT_DEBUG");
         if (debug && (strstr(debug, "ngx") || strstr(debug, "all")) && !atomic_exchange(logged, 1))
            OutputDebugStringA(p->type == 70 ? "neptune: KMT type 70 served\n" : "neptune: KMT type 31 served\n");
      }
#endif
      return 0;
   }
   if (tracked && synthetic) return (int32_t)0xc00000bbu;
   return vis_real_query ? vis_real_query(p) : (int32_t)0xc00000bbu;
}

#if defined(NPT_NGX_TEST_HOOKS)
int32_t npt_ngx_test_kmt_enum2(void *p) { return vis_kmt_enum2(p); }
void npt_ngx_test_kmt_set_query(int32_t (*fn)(struct vis_kmt_query *)) { vis_real_query = fn; }
int32_t npt_ngx_test_kmt_open(void *p) { return vis_kmt_open(p); }
int32_t npt_ngx_test_kmt_close(void *p) { return vis_kmt_close(p); }
int32_t npt_ngx_test_kmt_query(void *p) { return vis_kmt_query(p); }
#endif
#endif

#if defined(_WIN32) && NPT_NGX_SPOOF_ARCH_OK
static HMODULE vis_gdi, vis_win32u;
static SRWLOCK g_hags_lock = SRWLOCK_INIT;

static FARPROC
vis_kmt_hook_for_name(const char *name)
{
   if (!strcmp(name, "D3DKMTEnumAdapters2") || !strcmp(name, "NtGdiDdDDIEnumAdapters2"))
      return (FARPROC)(void *)vis_kmt_enum2;
   if (!strcmp(name, "D3DKMTOpenAdapterFromLuid") || !strcmp(name, "NtGdiDdDDIOpenAdapterFromLuid"))
      return (FARPROC)(void *)vis_kmt_open;
   if (!strcmp(name, "D3DKMTCloseAdapter") || !strcmp(name, "NtGdiDdDDICloseAdapter"))
      return (FARPROC)(void *)vis_kmt_close;
   if (!strcmp(name, "D3DKMTQueryAdapterInfo") || !strcmp(name, "NtGdiDdDDIQueryAdapterInfo"))
      return (FARPROC)(void *)vis_kmt_query;
   return NULL;
}

static FARPROC WINAPI
vis_hook_get_proc_address(HMODULE module, LPCSTR name)
{
   if ((module == vis_gdi || module == vis_win32u) && (uintptr_t)name > 0xffffu) {
      FARPROC hook = vis_kmt_hook_for_name(name);
      if (hook) return hook;
   }
   return GetProcAddress(module, name);
}

static bool
vis_rva_ok(size_t size, size_t rva, size_t length)
{
   return rva <= size && length <= size - rva;
}

static bool
vis_readable(const void *base, const void *address, size_t length)
{
   uintptr_t p = (uintptr_t)address;
   if (length > UINTPTR_MAX - p) return false;
   uintptr_t end = p + length;
   while (p < end) {
      MEMORY_BASIC_INFORMATION mbi;
      if (!VirtualQuery((const void *)p, &mbi, sizeof(mbi)) || mbi.AllocationBase != base || mbi.State != MEM_COMMIT ||
          (mbi.Protect & (PAGE_GUARD | PAGE_NOACCESS))) return false;
      DWORD prot = mbi.Protect & 0xff;
      if (prot != PAGE_READONLY && prot != PAGE_READWRITE && prot != PAGE_WRITECOPY &&
          prot != PAGE_EXECUTE_READ && prot != PAGE_EXECUTE_READWRITE &&
          prot != PAGE_EXECUTE_WRITECOPY) return false;
      uintptr_t region = (uintptr_t)mbi.BaseAddress;
      if (mbi.RegionSize > UINTPTR_MAX - region || region + mbi.RegionSize <= p) return false;
      p = region + mbi.RegionSize;
   }
   return true;
}

static bool
vis_string_ok(const void *base, const char *s, size_t limit)
{
   for (size_t i = 0; i < limit; ++i) {
      if (!vis_readable(base, s + i, 1)) return false;
      if (!s[i]) return true;
   }
   return false;
}

static void
vis_patch_module(HMODULE module, const void *address, size_t module_size)
{
   uint8_t *base = (uint8_t *)module;
   if (base != address || module_size < sizeof(IMAGE_DOS_HEADER)) return;
   IMAGE_DOS_HEADER *dos = (IMAGE_DOS_HEADER *)base;
   if (!vis_readable(base, dos, sizeof(*dos)) || dos->e_magic != IMAGE_DOS_SIGNATURE ||
       dos->e_lfanew < (LONG)sizeof(*dos) ||
       !vis_rva_ok(module_size, (size_t)dos->e_lfanew, sizeof(IMAGE_NT_HEADERS64)) ||
       (uintptr_t)base > UINTPTR_MAX - module_size) return;
   IMAGE_NT_HEADERS64 *nt = (IMAGE_NT_HEADERS64 *)(base + dos->e_lfanew);
   if (!vis_readable(base, nt, sizeof(*nt)) || nt->Signature != IMAGE_NT_SIGNATURE ||
       nt->OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR64_MAGIC ||
       nt->FileHeader.SizeOfOptionalHeader < offsetof(IMAGE_OPTIONAL_HEADER64, DataDirectory) +
          (IMAGE_DIRECTORY_ENTRY_IMPORT + 1) * sizeof(IMAGE_DATA_DIRECTORY) ||
       nt->OptionalHeader.NumberOfRvaAndSizes <= IMAGE_DIRECTORY_ENTRY_IMPORT) return;
   size_t size = nt->OptionalHeader.SizeOfImage;
   if (size > module_size || size > UINTPTR_MAX - (uintptr_t)base) return;
   IMAGE_DATA_DIRECTORY imports = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
   if (!vis_rva_ok(size, imports.VirtualAddress, imports.Size) || !imports.VirtualAddress) return;
   for (size_t off = 0; off + sizeof(IMAGE_IMPORT_DESCRIPTOR) <= imports.Size; off += sizeof(IMAGE_IMPORT_DESCRIPTOR)) {
      IMAGE_IMPORT_DESCRIPTOR *desc = (IMAGE_IMPORT_DESCRIPTOR *)(base + imports.VirtualAddress + off);
      if (!vis_readable(base, desc, sizeof(*desc))) break;
      if (!desc->Name) break;
      if (!vis_rva_ok(size, desc->Name, 1) || !desc->OriginalFirstThunk || !desc->FirstThunk) continue;
      const char *dll = (const char *)(base + desc->Name);
      if (!vis_string_ok(base, dll, size - desc->Name)) continue;
      bool kmt = !_stricmp(dll, "gdi32.dll") || !_stricmp(dll, "win32u.dll");
      bool kernel = !_stricmp(dll, "kernel32.dll") || !_stricmp(dll, "kernelbase.dll");
      if (!kmt && !kernel) continue;
      for (size_t i = 0;; ++i) {
         size_t src = (size_t)desc->OriginalFirstThunk + i * sizeof(IMAGE_THUNK_DATA64);
         size_t dst = (size_t)desc->FirstThunk + i * sizeof(IMAGE_THUNK_DATA64);
         if (!vis_rva_ok(size, src, sizeof(IMAGE_THUNK_DATA64)) || !vis_rva_ok(size, dst, sizeof(IMAGE_THUNK_DATA64))) break;
         IMAGE_THUNK_DATA64 *original = (IMAGE_THUNK_DATA64 *)(base + src);
         IMAGE_THUNK_DATA64 *entry = (IMAGE_THUNK_DATA64 *)(base + dst);
         if (((uintptr_t)entry & 7) || !vis_readable(base, original, sizeof(*original)) ||
             !vis_readable(base, entry, sizeof(*entry))) break;
         uint64_t value = original->u1.AddressOfData;
         if (!value) break;
         if (IMAGE_SNAP_BY_ORDINAL64(value) || !vis_rva_ok(size, value, 3)) continue;
         const char *name = (const char *)(base + value + 2);
         if (!vis_readable(base, base + value, 3) || !vis_string_ok(base, name, size - value - 2)) continue;
         FARPROC hook = NULL;
         if (kernel && !strcmp(name, "GetProcAddress")) hook = (FARPROC)(void *)vis_hook_get_proc_address;
         if (kmt) hook = vis_kmt_hook_for_name(name);
         if (hook && entry->u1.Function != (ULONGLONG)(uintptr_t)hook) {
            DWORD old;
            if (VirtualProtect(&entry->u1.Function, sizeof(entry->u1.Function), PAGE_READWRITE, &old)) {
               InterlockedExchangePointer((void * volatile *)&entry->u1.Function, (void *)hook);
               VirtualProtect(&entry->u1.Function, sizeof(entry->u1.Function), old, &old);
            }
         }
      }
   }
}

/* Only the verified position-independent Wine x64 syscall prologue or
 * ARM64EC 14-byte Fast-Forward Sequence (FFS) is relocatable. */
static void *
vis_detour(void *address, void *wrapper, void *volatile *slot)
{
   uint8_t *fn = address;
   static const uint8_t prefix[] = {0x4c, 0x8b, 0xd1, 0xb8};
   static const uint8_t suffix[] = {0xf6, 0x04, 0x25, 0x08, 0x03, 0xfe, 0x7f, 0x01};
   if (!fn || ((uintptr_t)fn & 7))
      return address;
   bool is_x64_syscall = !memcmp(fn, prefix, sizeof(prefix)) &&
                         !memcmp(fn + 8, suffix, sizeof(suffix));
   void *ffs_target = NULL;
#if defined(__arm64ec__) || defined(_M_ARM64EC)
   static const uint8_t ffs[] = {0x48, 0x8b, 0xc4, 0x48, 0x89, 0x58, 0x20, 0x55, 0x5d, 0xe9};
   if (!is_x64_syscall && !memcmp(fn, ffs, sizeof(ffs))) {
      int32_t ffs_rel = 0;
      memcpy(&ffs_rel, fn + 10, sizeof(ffs_rel));
      uintptr_t candidate = (uintptr_t)(fn + 14) + (intptr_t)ffs_rel;
      MEMORY_BASIC_INFORMATION fn_mbi, tgt_mbi;
      if (VirtualQuery(fn, &fn_mbi, sizeof(fn_mbi)) &&
          VirtualQuery((const void *)candidate, &tgt_mbi, sizeof(tgt_mbi)) &&
          tgt_mbi.AllocationBase == fn_mbi.AllocationBase &&
          tgt_mbi.State == MEM_COMMIT &&
          candidate != (uintptr_t)fn)
         ffs_target = (void *)candidate;
   }
#endif
   if (!is_x64_syscall && !ffs_target)
      return address;
   uintptr_t base = (uintptr_t)fn & ~(uintptr_t)0xffff;
   uint8_t *trampoline = NULL;
   for (uintptr_t distance = 0; distance <= 0x7fff0000u && !trampoline; distance += 0x10000u) {
      for (unsigned side = 0; side < 2; ++side) {
         if ((side == 0 && base < distance) || (side == 1 && base > UINTPTR_MAX - distance)) continue;
         uintptr_t candidate = side ? base + distance : base - distance;
         intptr_t rel = (intptr_t)(candidate + 32) - ((intptr_t)fn + 5);
         if (rel < INT32_MIN || rel > INT32_MAX) continue;
         trampoline = VirtualAlloc((void *)candidate, 4096, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
         if (trampoline) break;
      }
   }
   if (!trampoline) return address;
   const uint8_t jump[] = {0xff, 0x25, 0, 0, 0, 0};
   void *orig_entry = trampoline;
   if (is_x64_syscall) {
      memcpy(trampoline, fn, 16);
      memcpy(trampoline + 16, jump, sizeof(jump));
      uint64_t target = (uint64_t)(uintptr_t)(fn + 16);
      memcpy(trampoline + 22, &target, 8);
   } else {
      orig_entry = ffs_target;
   }
   memcpy(trampoline + 32, jump, sizeof(jump));
   uint64_t target = (uint64_t)(uintptr_t)wrapper;
   memcpy(trampoline + 38, &target, 8);
   FlushInstructionCache(GetCurrentProcess(), trampoline, 46);
   DWORD old, ignored;
   if (!VirtualProtect(fn, 8, PAGE_EXECUTE_READWRITE, &old)) {
      VirtualFree(trampoline, 0, MEM_RELEASE); return address;
   }
   LONG64 original, patch;
   uint8_t bytes[8] = {0xe9, 0, 0, 0, 0, 0x90, 0x90, 0x90};
   int32_t rel = (int32_t)((intptr_t)(trampoline + 32) - ((intptr_t)fn + 5));
   memcpy(bytes + 1, &rel, sizeof(rel));
   memcpy(&original, fn, sizeof(original));
   memcpy(&patch, bytes, sizeof(patch));
   InterlockedExchangePointer(slot, orig_entry);
   LONG64 previous = InterlockedCompareExchange64((volatile LONG64 *)fn, patch, original);
   FlushInstructionCache(GetCurrentProcess(), fn, 8);
   VirtualProtect(fn, 8, old, &ignored);
   if (previous != original) {
      InterlockedExchangePointer(slot, address);
      /* An IAT hook may already have observed the published trampoline. */
      return address;
   }
   return orig_entry;
}

void
WINAPI brinewell_dxgi_refresh_hags_hooks(void)
{
   if (!atomic_load(&g_npt_luid_valid) || !npt_ngx_visible_for_process()) return;
   AcquireSRWLockExclusive(&g_hags_lock);
   static bool pinned_once;
   if (!pinned_once) {
      HMODULE pinned = NULL;
      if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                              GET_MODULE_HANDLE_EX_FLAG_PIN,
                              (LPCWSTR)&brinewell_dxgi_refresh_hags_hooks, &pinned)) {
         ReleaseSRWLockExclusive(&g_hags_lock);
         return;
      }
      pinned_once = true;
   }
   if (!vis_gdi) {
      HMODULE gdi = GetModuleHandleW(L"gdi32.dll");
      if (!gdi) gdi = LoadLibraryW(L"gdi32.dll");
      if (gdi) {
         vis_gdi = gdi;
         vis_win32u = GetModuleHandleW(L"win32u.dll");
         unsigned win32u_detours = 0;
#define VIS_DETOUR(field, type, nt, gd, hook) do { \
         void *address = vis_win32u ? (void *)GetProcAddress(vis_win32u, nt) : NULL; \
         if (!address) address = (void *)GetProcAddress(gdi, gd); \
         void *result = vis_detour(address, (void *)hook, (void *volatile *)&field); \
         if (vis_win32u && address == (void *)GetProcAddress(vis_win32u, nt) && result != address) ++win32u_detours; \
         field = (type)result; \
      } while (0)
         VIS_DETOUR(vis_real_enum2, vis_enum2_fn, "NtGdiDdDDIEnumAdapters2", "D3DKMTEnumAdapters2", vis_kmt_enum2);
         VIS_DETOUR(vis_real_open, vis_open_fn, "NtGdiDdDDIOpenAdapterFromLuid", "D3DKMTOpenAdapterFromLuid", vis_kmt_open);
         VIS_DETOUR(vis_real_close, vis_close_fn, "NtGdiDdDDICloseAdapter", "D3DKMTCloseAdapter", vis_kmt_close);
         VIS_DETOUR(vis_real_query, vis_query_fn, "NtGdiDdDDIQueryAdapterInfo", "D3DKMTQueryAdapterInfo", vis_kmt_query);
#undef VIS_DETOUR
         const char *debug = getenv("NPT_DEBUG");
         if (debug && (strstr(debug, "ngx") || strstr(debug, "all"))) {
            char message[96];
            snprintf(message, sizeof(message), "neptune: KMT hooks installed, win32u detours=%u/4\n", win32u_detours);
            OutputDebugStringA(message);
         }
      }
   }
   if (vis_gdi) {
      static const WCHAR *const skip[] = {L"ntdll.dll", L"kernel32.dll", L"kernelbase.dll", L"gdi32.dll", L"win32u.dll", L"user32.dll", L"nvapi64.dll", L"nvngx.dll", L"_nvngx.dll", L"d3d12.dll", L"d3d12core.dll", L"d3d11.dll", L"dxgi.dll"};
      HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPMODULE, 0);
      if (snapshot != INVALID_HANDLE_VALUE) {
         MODULEENTRY32W entry = {0};
         entry.dwSize = sizeof(entry);
         if (Module32FirstW(snapshot, &entry)) do {
            bool excluded = false;
            for (unsigned i = 0; i < sizeof(skip) / sizeof(skip[0]); ++i)
               if (!_wcsicmp(entry.szModule, skip[i])) { excluded = true; break; }
            if (!excluded) {
               HMODULE held = NULL;
               if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS,
                                       (LPCWSTR)entry.modBaseAddr, &held)) continue;
               if (held == entry.hModule)
                  vis_patch_module(held, entry.modBaseAddr, entry.modBaseSize);
               FreeLibrary(held);
            }
         } while (Module32NextW(snapshot, &entry));
         CloseHandle(snapshot);
      }
   }
   ReleaseSRWLockExclusive(&g_hags_lock);
}
#endif

void
npt_dxgi_on_factory_created(void *factory_unk)
{
#if defined(_WIN32) && NPT_NGX_SPOOF_ARCH_OK
   static _Thread_local bool querying;
   if (!factory_unk || querying || atomic_load(&g_npt_luid_valid)) return;
   querying = true;
   typedef HRESULT (WINAPI *qi_fn)(void *, const GUID *, void **);
   typedef ULONG (WINAPI *release_fn)(void *);
   typedef HRESULT (WINAPI *enum_fn)(void *, UINT, void **);
   typedef HRESULT (WINAPI *desc_fn)(void *, DXGI_ADAPTER_DESC1 *);
   void **vt = *(void ***)factory_unk;
   void *factory = NULL;
   if (((qi_fn)vt[0])(factory_unk, &NPT_IID_IDXGIFactory1, &factory) == NPT_S_OK && factory) {
      void **fvt = *(void ***)factory;
      void *adapter = NULL;
      if (((enum_fn)fvt[12])(factory, 0, &adapter) == NPT_S_OK && adapter) {
         void **avt = *(void ***)adapter;
         DXGI_ADAPTER_DESC1 desc;
         ((desc_fn)avt[10])(adapter, &desc);
         ((release_fn)avt[2])(adapter);
      }
      ((release_fn)fvt[2])(factory);
   }
   querying = false;
#else
   (void)factory_unk;
#endif
}


static bool
adp_ngx_spoof_active(struct npt_com_base *adp)
{
#if !NPT_NGX_SPOOF_ARCH_OK
   return false;
#else
   if (!npt_ngx_visible_for_process())
      return false;
#if defined(_WIN32)
   /* This source is also in the common D3D libraries: use DXGI's owner. */
   HMODULE dxgi = LoadLibraryW(L"dxgi.dll");
   if (dxgi) {
      void (WINAPI *refresh)(void) = (void (WINAPI *)(void))(void *)
         GetProcAddress(dxgi, "brinewell_dxgi_refresh_hags_hooks");
      if (refresh) refresh();
      FreeLibrary(dxgi);
   }
#endif
   struct npt_adapter_aux *aux = adp->aux;
   if (!aux)
      return false;
   mtx_lock(&aux->lock);
   int caps = aux->ngx_caps;
   mtx_unlock(&aux->lock);
   if (caps)
      return caps > 0;

   int positive = 0;
   void *br = NULL;
   const GUID *iid = (const GUID *)&NPT_SR_IID_NGX_BRIDGE_V1;
   if (npt_ngx_bridge_query_interface(adp, iid, &br) == NPT_S_OK && br) {
      NptNgxBridgeV1 *b = br;
      uint32_t sr = 0;
      if (b->lpVtbl->Caps(b, &sr) == NPT_SR_RESULT_SUCCESS &&
           (sr & (NPT_NGX_CAP_SUPER_SAMPLING_D3D12 |
                  NPT_NGX_CAP_SUPER_SAMPLING_D3D11)))
         positive = 1;
      b->lpVtbl->Release(b);
   }
   mtx_lock(&aux->lock);
   aux->ngx_caps = positive ? 1 : -1;
   mtx_unlock(&aux->lock);
   return positive != 0;
#endif
}

static void
adp_spoof_desc(WCHAR description[128], UINT *vendor_id, UINT *device_id)
{
   static const char name[] = "NVIDIA GeForce RTX 4060";
   size_t i;
   for (i = 0; i < sizeof(name) - 1 && i < 127; i++)
      description[i] = (WCHAR)(uint8_t)name[i];
   description[i] = 0;
   *vendor_id = 0x10de;
   *device_id = 0x2882;
}

static HRESULT NPT_STDMETHODCALLTYPE
adp_GetDesc_override(void *self, DXGI_ADAPTER_DESC *pDesc)
{
   HRESULT hr = npt_idxgiadapter_default_GetDesc(self, pDesc);
   if (hr == NPT_S_OK && pDesc && adp_ngx_spoof_active(self)) {
      adp_spoof_desc(pDesc->Description, &pDesc->VendorId,
                     &pDesc->DeviceId);
      pDesc->Revision = 0xa1;
#if (defined(_WIN32) && NPT_NGX_SPOOF_ARCH_OK) || defined(NPT_NGX_TEST_HOOKS)
      atomic_store(&g_npt_luid, (uint64_t)pDesc->AdapterLuid.LowPart |
                   ((uint64_t)(uint32_t)pDesc->AdapterLuid.HighPart << 32));
      atomic_store(&g_npt_luid_valid, 1);
#if defined(_WIN32)
      brinewell_dxgi_refresh_hags_hooks();
#endif
#endif
   }
   return hr;
}

static HRESULT NPT_STDMETHODCALLTYPE
adp_GetDesc1_override(void *self, DXGI_ADAPTER_DESC1 *pDesc)
{
   HRESULT hr = npt_idxgiadapter1_default_GetDesc1(self, pDesc);
   if (hr == NPT_S_OK && pDesc && adp_ngx_spoof_active(self)) {
      adp_spoof_desc(pDesc->Description, &pDesc->VendorId,
                     &pDesc->DeviceId);
      pDesc->Revision = 0xa1;
#if (defined(_WIN32) && NPT_NGX_SPOOF_ARCH_OK) || defined(NPT_NGX_TEST_HOOKS)
      atomic_store(&g_npt_luid, (uint64_t)pDesc->AdapterLuid.LowPart |
                   ((uint64_t)(uint32_t)pDesc->AdapterLuid.HighPart << 32));
      atomic_store(&g_npt_luid_valid, 1);
#if defined(_WIN32)
      brinewell_dxgi_refresh_hags_hooks();
#endif
#endif
   }
   return hr;
}

static HRESULT NPT_STDMETHODCALLTYPE
adp_GetDesc2_override(void *self, DXGI_ADAPTER_DESC2 *pDesc)
{
   HRESULT hr = npt_idxgiadapter2_default_GetDesc2(self, pDesc);
   if (hr == NPT_S_OK && pDesc && adp_ngx_spoof_active(self)) {
      adp_spoof_desc(pDesc->Description, &pDesc->VendorId,
                     &pDesc->DeviceId);
      pDesc->Revision = 0xa1;
#if (defined(_WIN32) && NPT_NGX_SPOOF_ARCH_OK) || defined(NPT_NGX_TEST_HOOKS)
      atomic_store(&g_npt_luid, (uint64_t)pDesc->AdapterLuid.LowPart |
                   ((uint64_t)(uint32_t)pDesc->AdapterLuid.HighPart << 32));
      atomic_store(&g_npt_luid_valid, 1);
#if defined(_WIN32)
      brinewell_dxgi_refresh_hags_hooks();
#endif
#endif
   }
   return hr;
}

static HRESULT NPT_STDMETHODCALLTYPE
adp_GetDesc3_override(void *self, DXGI_ADAPTER_DESC3 *pDesc)
{
   HRESULT hr = npt_idxgiadapter4_default_GetDesc3(self, pDesc);
   if (hr == NPT_S_OK && pDesc && adp_ngx_spoof_active(self)) {
      adp_spoof_desc(pDesc->Description, &pDesc->VendorId,
                     &pDesc->DeviceId);
      pDesc->Revision = 0xa1;
#if (defined(_WIN32) && NPT_NGX_SPOOF_ARCH_OK) || defined(NPT_NGX_TEST_HOOKS)
      atomic_store(&g_npt_luid, (uint64_t)pDesc->AdapterLuid.LowPart |
                   ((uint64_t)(uint32_t)pDesc->AdapterLuid.HighPart << 32));
      atomic_store(&g_npt_luid_valid, 1);
#if defined(_WIN32)
      brinewell_dxgi_refresh_hags_hooks();
#endif
#endif
   }
   return hr;
}

static HRESULT NPT_STDMETHODCALLTYPE
adp3_RegisterHardwareContentProtectionTeardownStatusEvent_override(
   void *self, HANDLE hEvent, DWORD *pdwCookie)
{
   (void)self; (void)hEvent;
   if (pdwCookie) *pdwCookie = 0;
   return NPT_E_NOTIMPL;
}

static void NPT_STDMETHODCALLTYPE
adp3_UnregisterHardwareContentProtectionTeardownStatus_override(
   void *self, DWORD dwCookie)
{
   (void)self; (void)dwCookie;
}

static const GUID *const adapter_tiers[] = {
   &NPT_IID_IDXGIAdapter,  &NPT_IID_IDXGIAdapter1, &NPT_IID_IDXGIAdapter2,
   &NPT_IID_IDXGIAdapter3, &NPT_IID_IDXGIAdapter4, NULL,
};

void
npt_overrides_dxgi_adapter_init(void)
{
   NPT_REGISTER_OVERRIDE(idxgiadapter, 
      EnumOutputs, adp_EnumOutputs_override);
   NPT_REGISTER_OVERRIDE(idxgiadapter,
      GetDesc, adp_GetDesc_override);
   NPT_REGISTER_OVERRIDE(idxgiadapter,
      GetDesc1, adp_GetDesc1_override);
   NPT_REGISTER_OVERRIDE(idxgiadapter,
      GetDesc2, adp_GetDesc2_override);
   NPT_REGISTER_OVERRIDE(idxgiadapter,
      GetDesc3, adp_GetDesc3_override);

   NPT_REGISTER_OVERRIDE(idxgiadapter3, 
      RegisterHardwareContentProtectionTeardownStatusEvent,
      adp3_RegisterHardwareContentProtectionTeardownStatusEvent_override);
   NPT_REGISTER_OVERRIDE(idxgiadapter3, 
      UnregisterHardwareContentProtectionTeardownStatus,
      adp3_UnregisterHardwareContentProtectionTeardownStatus_override);

   npt_com_register_family(adapter_tiers,
                           sizeof(struct npt_adapter_aux),
                           adp_aux_init);
}
