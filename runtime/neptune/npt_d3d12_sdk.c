/*
 * Copyright 2026 Turing Software LLC
 * SPDX-License-Identifier: MIT
 *
 * Guest-local implementation of the Direct3D 12 Agility SDK configuration and
 * factory COM objects.  Neptune is always the active runtime for both D3DMetal
 * and Mullion backends, so SDK version/path selection succeeds locally and
 * device creation funnels through the shared npt_d3d12_create_device_internal
 * callback so capset gating, wrapper lifetime, and host hooks stay unified.
 */

#include "npt_d3d12_sdk.h"
#include "npt_cs.h"

#include "neptune-protocol/npt_protocol_client_id3d12deviceconfiguration.h"
#include "neptune-protocol/npt_protocol_client_id3d12devicefactory.h"
#include "neptune-protocol/npt_protocol_client_id3d12deviceremovedextendeddatasettings.h"
#include "neptune-protocol/npt_protocol_client_id3d12sdkconfiguration.h"

#include <stdatomic.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#define NPT_DXGI_ERROR_SDK_COMPONENT_MISSING ((HRESULT)0x887A002DL)

static const GUID npt_clsid_d3d12_debug = {
   0xf2352aeb, 0xdd84, 0x49fe,
   { 0xb9, 0x7b, 0xa9, 0xdc, 0xfd, 0xcc, 0x1b, 0x4f }
};
static const GUID npt_clsid_d3d12_dred = {
   0x4a75bbc4, 0x9ff4, 0x4ad8,
   { 0x9f, 0x18, 0xab, 0xae, 0x84, 0xdc, 0x5f, 0xf2 }
};
static const GUID npt_clsid_d3d12_sdk_configuration = {
   0x7cda6aca, 0xa03e, 0x49c8,
   { 0x94, 0x58, 0x03, 0x34, 0xd2, 0x0e, 0x07, 0xce }
};
static const GUID npt_clsid_d3d12_device_factory = {
   0x114863bf, 0xc386, 0x4aee,
   { 0xb3, 0x9d, 0x8f, 0x0b, 0xbb, 0x06, 0x29, 0x55 }
};
static const GUID npt_guid_experimental_shader_models = {
   0x76f5573e, 0xf13a, 0x40f5,
   { 0xb2, 0x97, 0x81, 0xce, 0x9e, 0x18, 0x93, 0x3f }
};

static _Atomic UINT g_sdk_version = 0;
static _Atomic uint32_t g_factory_flags = D3D12_DEVICE_FACTORY_FLAG_NONE;
static _Atomic bool g_experimental_shader_models = false;

static inline bool
guid_eq(const GUID *a, const GUID *b)
{
   return a && b && memcmp(a, b, sizeof(GUID)) == 0;
}

static UINT
effective_sdk_version(const struct npt_d3d12_sdk_ops *ops, UINT requested)
{
   UINT v = NPT_D3D12_DEFAULT_SDK_VERSION;
   UINT configured = atomic_load_explicit(&g_sdk_version, memory_order_acquire);
   if (configured > v)
      v = configured;
   if (ops && ops->query_app_sdk_version) {
      UINT app = ops->query_app_sdk_version();
      if (app > v)
         v = app;
   }
   if (requested > v)
      v = requested;
   return v;
}

static HRESULT
validate_experimental_features(UINT num_features, const IID *iids,
                               bool *enable_shader_models)
{
   if (num_features && !iids)
      return NPT_E_INVALIDARG;
   bool shader_models = false;
   for (UINT i = 0; i < num_features; i++) {
      if (guid_eq(&iids[i], &npt_guid_experimental_shader_models))
         shader_models = true;
      else
         return NPT_E_NOINTERFACE;
   }
   if (enable_shader_models && shader_models)
      *enable_shader_models = true;
   return NPT_S_OK;
}

static HRESULT
copy_enabled_experimental_features(bool experimental_shader_models,
                                   GUID *guids, UINT num_guids)
{
   const UINT count = experimental_shader_models ? 1u : 0u;
   if (num_guids < count)
      return NPT_E_INVALIDARG;
   if (num_guids > 0 && !guids)
      return NPT_E_INVALIDARG;
   if (count > 0)
      guids[0] = npt_guid_experimental_shader_models;
   return NPT_S_OK;
}

/* ================================================================== */
/* ID3D12DeviceFactory + ID3D12DeviceConfiguration{,1}                */
/* ================================================================== */

struct npt_device_factory {
   const struct npt_id3d12devicefactory_client_vtbl *factory_vtbl;
   const struct npt_id3d12deviceconfiguration1_client_vtbl *config_vtbl;
   _Atomic ULONG ref;
   struct npt_d3d12_sdk_ops ops;
   UINT sdk_version;
   _Atomic uint32_t flags;
   _Atomic bool experimental_shader_models;
};

static struct npt_device_factory *
factory_from_config(void *self)
{
   return (struct npt_device_factory *)((uint8_t *)self -
      offsetof(struct npt_device_factory, config_vtbl));
}

static ULONG NPT_STDMETHODCALLTYPE
factory_AddRef(void *self)
{
   struct npt_device_factory *f = self;
   return atomic_fetch_add_explicit(&f->ref, 1, memory_order_relaxed) + 1;
}

static ULONG NPT_STDMETHODCALLTYPE
factory_Release(void *self)
{
   struct npt_device_factory *f = self;
   ULONG cur = atomic_fetch_sub_explicit(&f->ref, 1, memory_order_acq_rel) - 1;
   if (cur == 0)
      free(f);
   return cur;
}

static HRESULT NPT_STDMETHODCALLTYPE
factory_QueryInterface(void *self, REFIID riid, void **ppv)
{
   struct npt_device_factory *f = self;
   if (!ppv)
      return NPT_E_POINTER;
   *ppv = NULL;
   if (!riid)
      return NPT_E_INVALIDARG;

   if (guid_eq(riid, &NPT_IID_IUnknown) ||
       guid_eq(riid, &NPT_IID_ID3D12DeviceFactory)) {
      factory_AddRef(f);
      *ppv = &f->factory_vtbl;
      return NPT_S_OK;
   }
   if (guid_eq(riid, &NPT_IID_ID3D12DeviceConfiguration) ||
       guid_eq(riid, &NPT_IID_ID3D12DeviceConfiguration1)) {
      factory_AddRef(f);
      *ppv = &f->config_vtbl;
      return NPT_S_OK;
   }
   return NPT_E_NOINTERFACE;
}

static HRESULT NPT_STDMETHODCALLTYPE
factory_InitializeFromGlobalState(void *self)
{
   struct npt_device_factory *f = self;
   atomic_store_explicit(
      &f->flags,
      atomic_load_explicit(&g_factory_flags, memory_order_acquire),
      memory_order_release);
   atomic_store_explicit(
      &f->experimental_shader_models,
      atomic_load_explicit(&g_experimental_shader_models, memory_order_acquire),
      memory_order_release);
   return NPT_S_OK;
}

static HRESULT NPT_STDMETHODCALLTYPE
factory_ApplyToGlobalState(void *self)
{
   struct npt_device_factory *f = self;
   atomic_store_explicit(
      &g_factory_flags,
      atomic_load_explicit(&f->flags, memory_order_acquire),
      memory_order_release);
   atomic_store_explicit(
      &g_experimental_shader_models,
      atomic_load_explicit(&f->experimental_shader_models, memory_order_acquire),
      memory_order_release);
   if (f->sdk_version)
      atomic_store_explicit(&g_sdk_version, f->sdk_version, memory_order_release);
   return NPT_S_OK;
}

static HRESULT NPT_STDMETHODCALLTYPE
factory_SetFlags(void *self, D3D12_DEVICE_FACTORY_FLAGS flags)
{
   struct npt_device_factory *f = self;
   atomic_store_explicit(&f->flags, (uint32_t)flags, memory_order_release);
   return NPT_S_OK;
}

static D3D12_DEVICE_FACTORY_FLAGS NPT_STDMETHODCALLTYPE
factory_GetFlags(void *self)
{
   struct npt_device_factory *f = self;
   return (D3D12_DEVICE_FACTORY_FLAGS)atomic_load_explicit(
      &f->flags, memory_order_acquire);
}

static HRESULT NPT_STDMETHODCALLTYPE
factory_GetConfigurationInterface(void *self, const CLSID *clsid,
                                  const IID *iid, void **ppv)
{
   struct npt_device_factory *f = self;
   if (!clsid || !iid)
      return NPT_E_INVALIDARG;
   if (ppv)
      *ppv = NULL;
   if (guid_eq(clsid, &npt_clsid_d3d12_device_factory)) {
      if (!ppv) {
         if (guid_eq(iid, &NPT_IID_IUnknown) ||
             guid_eq(iid, &NPT_IID_ID3D12DeviceFactory) ||
             guid_eq(iid, &NPT_IID_ID3D12DeviceConfiguration) ||
             guid_eq(iid, &NPT_IID_ID3D12DeviceConfiguration1))
            return NPT_S_FALSE;
         return NPT_E_NOINTERFACE;
      }
      return factory_QueryInterface(f, iid, ppv);
   }
   return npt_d3d12_sdk_get_interface(&f->ops, clsid, iid, ppv);
}

static HRESULT NPT_STDMETHODCALLTYPE
factory_EnableExperimentalFeatures(void *self, UINT num_features,
                                   const IID *iids, void *config_structs,
                                   UINT *config_struct_sizes)
{
   struct npt_device_factory *f = self;
   (void)config_structs;
   (void)config_struct_sizes;
   bool enable_sm = false;
   HRESULT hr = validate_experimental_features(num_features, iids, &enable_sm);
   if (hr == NPT_S_OK && enable_sm)
      atomic_store_explicit(&f->experimental_shader_models, true,
                            memory_order_release);
   return hr;
}

static HRESULT NPT_STDMETHODCALLTYPE
factory_CreateDevice(void *self, IUnknown *adapter,
                     D3D_FEATURE_LEVEL feature_level, const IID *riid,
                     void **ppv_device)
{
   struct npt_device_factory *f = self;
   if (!f->ops.create_device) {
      if (ppv_device)
         *ppv_device = NULL;
      return NPT_E_FAIL;
   }
   if (f->sdk_version) {
      UINT cur = atomic_load_explicit(&g_sdk_version, memory_order_relaxed);
      while (f->sdk_version > cur &&
             !atomic_compare_exchange_weak_explicit(
                &g_sdk_version, &cur, f->sdk_version,
                memory_order_release, memory_order_relaxed)) {
      }
   }
   return f->ops.create_device(adapter, feature_level, riid, ppv_device);
}

static const struct npt_id3d12devicefactory_client_vtbl g_factory_vtbl = {
   .QueryInterface = factory_QueryInterface,
   .AddRef = factory_AddRef,
   .Release = factory_Release,
   .InitializeFromGlobalState = factory_InitializeFromGlobalState,
   .ApplyToGlobalState = factory_ApplyToGlobalState,
   .SetFlags = factory_SetFlags,
   .GetFlags = factory_GetFlags,
   .GetConfigurationInterface = factory_GetConfigurationInterface,
   .EnableExperimentalFeatures = factory_EnableExperimentalFeatures,
   .CreateDevice = factory_CreateDevice,
};

static HRESULT NPT_STDMETHODCALLTYPE
factory_cfg_QueryInterface(void *self, REFIID riid, void **ppv)
{
   return factory_QueryInterface(factory_from_config(self), riid, ppv);
}

static ULONG NPT_STDMETHODCALLTYPE
factory_cfg_AddRef(void *self)
{
   return factory_AddRef(factory_from_config(self));
}

static ULONG NPT_STDMETHODCALLTYPE
factory_cfg_Release(void *self)
{
   return factory_Release(factory_from_config(self));
}

static D3D12_DEVICE_CONFIGURATION_DESC * NPT_STDMETHODCALLTYPE
factory_cfg_GetDesc(void *self, D3D12_DEVICE_CONFIGURATION_DESC *_ret_out)
{
   struct npt_device_factory *f = factory_from_config(self);
   if (!_ret_out)
      return NULL;
   const bool exp_sm = atomic_load_explicit(&f->experimental_shader_models,
                                            memory_order_acquire);
   memset(_ret_out, 0, sizeof(*_ret_out));
   _ret_out->Flags = D3D12_DEVICE_FLAG_NONE;
   _ret_out->GpuBasedValidationFlags = 0;
   _ret_out->SDKVersion = effective_sdk_version(&f->ops, f->sdk_version);
   _ret_out->NumEnabledExperimentalFeatures = exp_sm ? 1u : 0u;
   return _ret_out;
}

static HRESULT NPT_STDMETHODCALLTYPE
factory_cfg_GetEnabledExperimentalFeatures(void *self, GUID *guids,
                                           UINT num_guids)
{
   struct npt_device_factory *f = factory_from_config(self);
   return copy_enabled_experimental_features(
      atomic_load_explicit(&f->experimental_shader_models, memory_order_acquire),
      guids, num_guids);
}

static HRESULT NPT_STDMETHODCALLTYPE
factory_cfg_SerializeVersionedRootSignature(
   void *self, const D3D12_VERSIONED_ROOT_SIGNATURE_DESC *desc,
   ID3DBlob **pp_result, ID3DBlob **pp_error)
{
   struct npt_device_factory *f = factory_from_config(self);
   if (!f->ops.serialize_versioned_rs) {
      if (pp_result)
         *pp_result = NULL;
      if (pp_error)
         *pp_error = NULL;
      return NPT_E_NOTIMPL;
   }
   return f->ops.serialize_versioned_rs(desc, pp_result, pp_error);
}

static HRESULT NPT_STDMETHODCALLTYPE
factory_cfg_CreateVersionedRootSignatureDeserializer(
   void *self, const void *blob, SIZE_T size, const IID *riid,
   void **ppv_deserializer)
{
   struct npt_device_factory *f = factory_from_config(self);
   if (!f->ops.create_versioned_rs_deserializer) {
      if (ppv_deserializer)
         *ppv_deserializer = NULL;
      return NPT_E_NOTIMPL;
   }
   return f->ops.create_versioned_rs_deserializer(blob, size, riid,
                                                  ppv_deserializer);
}

static HRESULT NPT_STDMETHODCALLTYPE
factory_cfg_CreateVersionedRootSignatureDeserializerFromSubobjectInLibrary(
   void *self, const void *library_blob, SIZE_T size,
   const WCHAR *root_sig_subobject_name, const IID *riid,
   void **ppv_deserializer)
{
   (void)self;
   (void)library_blob;
   (void)size;
   (void)root_sig_subobject_name;
   (void)riid;
   if (ppv_deserializer)
      *ppv_deserializer = NULL;
   return NPT_E_NOTIMPL;
}

static const struct npt_id3d12deviceconfiguration1_client_vtbl
   g_factory_cfg_vtbl = {
   .QueryInterface = factory_cfg_QueryInterface,
   .AddRef = factory_cfg_AddRef,
   .Release = factory_cfg_Release,
   .GetDesc = factory_cfg_GetDesc,
   .GetEnabledExperimentalFeatures = factory_cfg_GetEnabledExperimentalFeatures,
   .SerializeVersionedRootSignature = factory_cfg_SerializeVersionedRootSignature,
   .CreateVersionedRootSignatureDeserializer =
      factory_cfg_CreateVersionedRootSignatureDeserializer,
   .CreateVersionedRootSignatureDeserializerFromSubobjectInLibrary =
      factory_cfg_CreateVersionedRootSignatureDeserializerFromSubobjectInLibrary,
};

static HRESULT
create_device_factory(const struct npt_d3d12_sdk_ops *ops, UINT sdk_version,
                      REFIID riid, void **ppv)
{
   if (!ppv)
      return NPT_E_POINTER;
   *ppv = NULL;
   if (!riid)
      return NPT_E_INVALIDARG;

   struct npt_device_factory *f = calloc(1, sizeof(*f));
   if (!f)
      return NPT_E_OUTOFMEMORY;

   f->factory_vtbl = &g_factory_vtbl;
   f->config_vtbl = &g_factory_cfg_vtbl;
   atomic_init(&f->ref, 1);
   if (ops)
      f->ops = *ops;
   f->sdk_version = sdk_version;
   atomic_init(&f->flags, D3D12_DEVICE_FACTORY_FLAG_NONE);
   atomic_init(&f->experimental_shader_models,
               atomic_load_explicit(&g_experimental_shader_models,
                                    memory_order_acquire));

   HRESULT hr = factory_QueryInterface(f, riid, ppv);
   factory_Release(f);
   return hr;
}

/* ================================================================== */
/* ID3D12SDKConfiguration / ID3D12SDKConfiguration1                   */
/* ================================================================== */

struct npt_sdk_config {
   const struct npt_id3d12sdkconfiguration1_client_vtbl *vtbl;
   _Atomic ULONG ref;
   struct npt_d3d12_sdk_ops ops;
};

static ULONG NPT_STDMETHODCALLTYPE
sdkcfg_AddRef(void *self)
{
   struct npt_sdk_config *c = self;
   return atomic_fetch_add_explicit(&c->ref, 1, memory_order_relaxed) + 1;
}

static ULONG NPT_STDMETHODCALLTYPE
sdkcfg_Release(void *self)
{
   struct npt_sdk_config *c = self;
   ULONG cur = atomic_fetch_sub_explicit(&c->ref, 1, memory_order_acq_rel) - 1;
   if (cur == 0)
      free(c);
   return cur;
}

static HRESULT NPT_STDMETHODCALLTYPE
sdkcfg_QueryInterface(void *self, REFIID riid, void **ppv)
{
   if (!ppv)
      return NPT_E_POINTER;
   *ppv = NULL;
   if (!riid)
      return NPT_E_INVALIDARG;

   if (guid_eq(riid, &NPT_IID_IUnknown) ||
       guid_eq(riid, &NPT_IID_ID3D12SDKConfiguration) ||
       guid_eq(riid, &NPT_IID_ID3D12SDKConfiguration1)) {
      sdkcfg_AddRef(self);
      *ppv = self;
      return NPT_S_OK;
   }
   return NPT_E_NOINTERFACE;
}

static HRESULT NPT_STDMETHODCALLTYPE
sdkcfg_SetSDKVersion(void *self, UINT sdk_version, const CHAR *sdk_path)
{
   (void)self;
   (void)sdk_path;
   if (sdk_version)
      atomic_store_explicit(&g_sdk_version, sdk_version, memory_order_release);
   return NPT_S_OK;
}

static HRESULT NPT_STDMETHODCALLTYPE
sdkcfg_CreateDeviceFactory(void *self, UINT sdk_version, const CHAR *sdk_path,
                           const IID *riid, void **ppv_factory)
{
   struct npt_sdk_config *c = self;
   (void)sdk_path;
   return create_device_factory(&c->ops, sdk_version, riid, ppv_factory);
}

static void NPT_STDMETHODCALLTYPE
sdkcfg_FreeUnusedSDKs(void *self)
{
   (void)self;
}

static const struct npt_id3d12sdkconfiguration1_client_vtbl g_sdkcfg_vtbl = {
   .QueryInterface = sdkcfg_QueryInterface,
   .AddRef = sdkcfg_AddRef,
   .Release = sdkcfg_Release,
   .SetSDKVersion = sdkcfg_SetSDKVersion,
   .CreateDeviceFactory = sdkcfg_CreateDeviceFactory,
   .FreeUnusedSDKs = sdkcfg_FreeUnusedSDKs,
};

/* ================================================================== */
/* ID3D12DeviceRemovedExtendedDataSettings{,1,2}                      */
/* ================================================================== */

struct npt_dred_settings {
   const struct npt_id3d12deviceremovedextendeddatasettings2_client_vtbl *vtbl;
   _Atomic ULONG ref;
};

static ULONG NPT_STDMETHODCALLTYPE
dred_AddRef(void *self)
{
   struct npt_dred_settings *d = self;
   return atomic_fetch_add_explicit(&d->ref, 1, memory_order_relaxed) + 1;
}

static ULONG NPT_STDMETHODCALLTYPE
dred_Release(void *self)
{
   struct npt_dred_settings *d = self;
   ULONG cur = atomic_fetch_sub_explicit(&d->ref, 1, memory_order_acq_rel) - 1;
   if (cur == 0)
      free(d);
   return cur;
}

static HRESULT NPT_STDMETHODCALLTYPE
dred_QueryInterface(void *self, REFIID riid, void **ppv)
{
   if (!ppv)
      return NPT_E_POINTER;
   *ppv = NULL;
   if (!riid)
      return NPT_E_INVALIDARG;

   if (guid_eq(riid, &NPT_IID_IUnknown) ||
       guid_eq(riid, &NPT_IID_ID3D12DeviceRemovedExtendedDataSettings) ||
       guid_eq(riid, &NPT_IID_ID3D12DeviceRemovedExtendedDataSettings1) ||
       guid_eq(riid, &NPT_IID_ID3D12DeviceRemovedExtendedDataSettings2)) {
      dred_AddRef(self);
      *ppv = self;
      return NPT_S_OK;
   }
   return NPT_E_NOINTERFACE;
}

static void NPT_STDMETHODCALLTYPE
dred_SetAutoBreadcrumbsEnablement(void *self, D3D12_DRED_ENABLEMENT enablement)
{
   (void)self;
   (void)enablement;
}

static void NPT_STDMETHODCALLTYPE
dred_SetPageFaultEnablement(void *self, D3D12_DRED_ENABLEMENT enablement)
{
   (void)self;
   (void)enablement;
}

static void NPT_STDMETHODCALLTYPE
dred_SetWatsonDumpEnablement(void *self, D3D12_DRED_ENABLEMENT enablement)
{
   (void)self;
   (void)enablement;
}

static void NPT_STDMETHODCALLTYPE
dred_SetBreadcrumbContextEnablement(void *self,
                                    D3D12_DRED_ENABLEMENT enablement)
{
   (void)self;
   (void)enablement;
}

static void NPT_STDMETHODCALLTYPE
dred_UseMarkersOnlyAutoBreadcrumbs(void *self, BOOL markers_only)
{
   (void)self;
   (void)markers_only;
}

static const struct npt_id3d12deviceremovedextendeddatasettings2_client_vtbl
   g_dred_vtbl = {
   .QueryInterface = dred_QueryInterface,
   .AddRef = dred_AddRef,
   .Release = dred_Release,
   .SetAutoBreadcrumbsEnablement = dred_SetAutoBreadcrumbsEnablement,
   .SetPageFaultEnablement = dred_SetPageFaultEnablement,
   .SetWatsonDumpEnablement = dred_SetWatsonDumpEnablement,
   .SetBreadcrumbContextEnablement = dred_SetBreadcrumbContextEnablement,
   .UseMarkersOnlyAutoBreadcrumbs = dred_UseMarkersOnlyAutoBreadcrumbs,
};

/* ================================================================== */
/* ID3D12Device -> ID3D12DeviceConfiguration{,1} tear-off             */
/* ================================================================== */

typedef HRESULT (NPT_STDMETHODCALLTYPE *npt_unk_qi_fn)(void *, REFIID, void **);
typedef ULONG   (NPT_STDMETHODCALLTYPE *npt_unk_ref_fn)(void *);

struct npt_device_config_tearoff {
   const struct npt_id3d12deviceconfiguration1_client_vtbl *vtbl;
   _Atomic ULONG ref;
   void *owner;
   struct npt_d3d12_sdk_ops ops;
};

static ULONG NPT_STDMETHODCALLTYPE
devcfg_AddRef(void *self)
{
   struct npt_device_config_tearoff *c = self;
   return atomic_fetch_add_explicit(&c->ref, 1, memory_order_relaxed) + 1;
}

static ULONG NPT_STDMETHODCALLTYPE
devcfg_Release(void *self)
{
   struct npt_device_config_tearoff *c = self;
   ULONG cur = atomic_fetch_sub_explicit(&c->ref, 1, memory_order_acq_rel) - 1;
   if (cur == 0) {
      void *owner = c->owner;
      free(c);
      if (owner) {
         void **vt = *(void ***)owner;
         ((npt_unk_ref_fn)vt[2])(owner);
      }
   }
   return cur;
}

static HRESULT NPT_STDMETHODCALLTYPE
devcfg_QueryInterface(void *self, REFIID riid, void **ppv)
{
   struct npt_device_config_tearoff *c = self;
   if (!ppv)
      return NPT_E_POINTER;
   *ppv = NULL;
   if (!riid)
      return NPT_E_INVALIDARG;

   if (guid_eq(riid, &NPT_IID_ID3D12DeviceConfiguration) ||
       guid_eq(riid, &NPT_IID_ID3D12DeviceConfiguration1)) {
      devcfg_AddRef(c);
      *ppv = c;
      return NPT_S_OK;
   }
   if (c->owner) {
      void **vt = *(void ***)c->owner;
      return ((npt_unk_qi_fn)vt[0])(c->owner, riid, ppv);
   }
   return NPT_E_NOINTERFACE;
}

static D3D12_DEVICE_CONFIGURATION_DESC * NPT_STDMETHODCALLTYPE
devcfg_GetDesc(void *self, D3D12_DEVICE_CONFIGURATION_DESC *_ret_out)
{
   struct npt_device_config_tearoff *c = self;
   if (!_ret_out)
      return NULL;
   const bool exp_sm = atomic_load_explicit(&g_experimental_shader_models,
                                            memory_order_acquire);
   memset(_ret_out, 0, sizeof(*_ret_out));
   _ret_out->Flags = D3D12_DEVICE_FLAG_NONE;
   _ret_out->GpuBasedValidationFlags = 0;
   _ret_out->SDKVersion = effective_sdk_version(&c->ops, 0);
   _ret_out->NumEnabledExperimentalFeatures = exp_sm ? 1u : 0u;
   return _ret_out;
}

static HRESULT NPT_STDMETHODCALLTYPE
devcfg_GetEnabledExperimentalFeatures(void *self, GUID *guids, UINT num_guids)
{
   (void)self;
   return copy_enabled_experimental_features(
      atomic_load_explicit(&g_experimental_shader_models, memory_order_acquire),
      guids, num_guids);
}

static HRESULT NPT_STDMETHODCALLTYPE
devcfg_SerializeVersionedRootSignature(
   void *self, const D3D12_VERSIONED_ROOT_SIGNATURE_DESC *desc,
   ID3DBlob **pp_result, ID3DBlob **pp_error)
{
   struct npt_device_config_tearoff *c = self;
   if (!c->ops.serialize_versioned_rs) {
      if (pp_result)
         *pp_result = NULL;
      if (pp_error)
         *pp_error = NULL;
      return NPT_E_NOTIMPL;
   }
   return c->ops.serialize_versioned_rs(desc, pp_result, pp_error);
}

static HRESULT NPT_STDMETHODCALLTYPE
devcfg_CreateVersionedRootSignatureDeserializer(
   void *self, const void *blob, SIZE_T size, const IID *riid,
   void **ppv_deserializer)
{
   struct npt_device_config_tearoff *c = self;
   if (!c->ops.create_versioned_rs_deserializer) {
      if (ppv_deserializer)
         *ppv_deserializer = NULL;
      return NPT_E_NOTIMPL;
   }
   return c->ops.create_versioned_rs_deserializer(blob, size, riid,
                                                  ppv_deserializer);
}

static const struct npt_id3d12deviceconfiguration1_client_vtbl
   g_devcfg_vtbl = {
   .QueryInterface = devcfg_QueryInterface,
   .AddRef = devcfg_AddRef,
   .Release = devcfg_Release,
   .GetDesc = devcfg_GetDesc,
   .GetEnabledExperimentalFeatures = devcfg_GetEnabledExperimentalFeatures,
   .SerializeVersionedRootSignature = devcfg_SerializeVersionedRootSignature,
   .CreateVersionedRootSignatureDeserializer =
      devcfg_CreateVersionedRootSignatureDeserializer,
   .CreateVersionedRootSignatureDeserializerFromSubobjectInLibrary =
      factory_cfg_CreateVersionedRootSignatureDeserializerFromSubobjectInLibrary,
};

/* ================================================================== */
/* Public entry points                                                */
/* ================================================================== */

HRESULT
npt_d3d12_sdk_get_interface(const struct npt_d3d12_sdk_ops *ops,
                            REFIID rclsid, REFIID riid, void **ppv)
{
   if (guid_eq(rclsid, &npt_clsid_d3d12_debug)) {
      if (ppv)
         *ppv = NULL;
      return NPT_DXGI_ERROR_SDK_COMPONENT_MISSING;
   }
   if (ppv)
      *ppv = NULL;
   if (!rclsid || !riid)
      return NPT_E_INVALIDARG;

   if (guid_eq(rclsid, &npt_clsid_d3d12_sdk_configuration)) {
      if (!ppv) {
         if (guid_eq(riid, &NPT_IID_IUnknown) ||
             guid_eq(riid, &NPT_IID_ID3D12SDKConfiguration) ||
             guid_eq(riid, &NPT_IID_ID3D12SDKConfiguration1))
            return NPT_S_FALSE;
         return NPT_E_NOINTERFACE;
      }
      struct npt_sdk_config *c = calloc(1, sizeof(*c));
      if (!c)
         return NPT_E_OUTOFMEMORY;
      c->vtbl = &g_sdkcfg_vtbl;
      atomic_init(&c->ref, 1);
      if (ops)
         c->ops = *ops;
      HRESULT hr = sdkcfg_QueryInterface(c, riid, ppv);
      sdkcfg_Release(c);
      return hr;
   }

   if (guid_eq(rclsid, &npt_clsid_d3d12_device_factory)) {
      if (!ppv) {
         if (guid_eq(riid, &NPT_IID_IUnknown) ||
             guid_eq(riid, &NPT_IID_ID3D12DeviceFactory) ||
             guid_eq(riid, &NPT_IID_ID3D12DeviceConfiguration) ||
             guid_eq(riid, &NPT_IID_ID3D12DeviceConfiguration1))
            return NPT_S_FALSE;
         return NPT_E_NOINTERFACE;
      }
      return create_device_factory(ops, 0, riid, ppv);
   }

   if (guid_eq(rclsid, &npt_clsid_d3d12_dred)) {
      if (!ppv) {
         if (guid_eq(riid, &NPT_IID_IUnknown) ||
             guid_eq(riid, &NPT_IID_ID3D12DeviceRemovedExtendedDataSettings) ||
             guid_eq(riid, &NPT_IID_ID3D12DeviceRemovedExtendedDataSettings1) ||
             guid_eq(riid, &NPT_IID_ID3D12DeviceRemovedExtendedDataSettings2))
            return NPT_S_FALSE;
         return NPT_E_NOINTERFACE;
      }
      struct npt_dred_settings *d = calloc(1, sizeof(*d));
      if (!d)
         return NPT_E_OUTOFMEMORY;
      d->vtbl = &g_dred_vtbl;
      atomic_init(&d->ref, 1);
      HRESULT hr = dred_QueryInterface(d, riid, ppv);
      dred_Release(d);
      return hr;
   }

   return NPT_E_NOINTERFACE;
}

HRESULT
npt_d3d12_sdk_enable_experimental_features(
   UINT num_features, const IID *iids,
   void *config_structs, UINT *config_struct_sizes)
{
   (void)config_structs;
   (void)config_struct_sizes;
   bool enable_sm = false;
   HRESULT hr = validate_experimental_features(num_features, iids, &enable_sm);
   if (hr == NPT_S_OK && enable_sm)
      atomic_store_explicit(&g_experimental_shader_models, true,
                            memory_order_release);
   return hr;
}

HRESULT
npt_d3d12_sdk_device_config_qi(const struct npt_d3d12_sdk_ops *ops,
                               void *owner_device, REFIID riid, void **ppv)
{
   if (!owner_device || !riid)
      return NPT_E_NOINTERFACE;
   if (!guid_eq(riid, &NPT_IID_ID3D12DeviceConfiguration) &&
       !guid_eq(riid, &NPT_IID_ID3D12DeviceConfiguration1))
      return NPT_E_NOINTERFACE;
   if (!ppv)
      return NPT_E_POINTER;
   *ppv = NULL;

   struct npt_device_config_tearoff *c = calloc(1, sizeof(*c));
   if (!c)
      return NPT_E_OUTOFMEMORY;

   c->vtbl = &g_devcfg_vtbl;
   atomic_init(&c->ref, 1);
   c->owner = owner_device;
   if (ops)
      c->ops = *ops;

   void **vt = *(void ***)owner_device;
   ((npt_unk_ref_fn)vt[1])(owner_device);

   *ppv = c;
   return NPT_S_OK;
}

void
npt_d3d12_sdk_reset_for_test(void)
{
   atomic_store_explicit(&g_sdk_version, 0, memory_order_release);
   atomic_store_explicit(&g_factory_flags, D3D12_DEVICE_FACTORY_FLAG_NONE,
                         memory_order_release);
   atomic_store_explicit(&g_experimental_shader_models, false,
                         memory_order_release);
}
