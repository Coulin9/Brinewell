/*
 * Copyright 2026 Turing Software LLC
 * SPDX-License-Identifier: MIT
 *
 * Host-buildable unit tests for Neptune's guest-local Direct3D 12 Agility SDK
 * interfaces (D3D12GetInterface, ID3D12SDKConfiguration{,1},
 * ID3D12DeviceFactory, ID3D12DeviceConfiguration{,1}, DRED settings, and
 * D3D12EnableExperimentalFeatures).
 */

#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../npt_cs.h"
#include "../npt_d3d12_sdk.h"
#include "../neptune-protocol/npt_protocol_client_id3d12deviceconfiguration.h"
#include "../neptune-protocol/npt_protocol_client_id3d12devicefactory.h"
#include "../neptune-protocol/npt_protocol_client_id3d12deviceremovedextendeddatasettings.h"
#include "../neptune-protocol/npt_protocol_client_id3d12sdkconfiguration.h"

#define CHECK(expr) do { \
   if (!(expr)) { \
      fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #expr); \
      exit(1); \
   } \
} while (0)

#define NPT_DXGI_ERROR_SDK_COMPONENT_MISSING ((HRESULT)0x887A002DL)

static const GUID k_clsid_debug = {
   0xf2352aeb, 0xdd84, 0x49fe,
   { 0xb9, 0x7b, 0xa9, 0xdc, 0xfd, 0xcc, 0x1b, 0x4f }
};
static const GUID k_clsid_dred = {
   0x4a75bbc4, 0x9ff4, 0x4ad8,
   { 0x9f, 0x18, 0xab, 0xae, 0x84, 0xdc, 0x5f, 0xf2 }
};
static const GUID k_clsid_sdk_config = {
   0x7cda6aca, 0xa03e, 0x49c8,
   { 0x94, 0x58, 0x03, 0x34, 0xd2, 0x0e, 0x07, 0xce }
};
static const GUID k_clsid_device_factory = {
   0x114863bf, 0xc386, 0x4aee,
   { 0xb3, 0x9d, 0x8f, 0x0b, 0xbb, 0x06, 0x29, 0x55 }
};
static const GUID k_exp_shader_models = {
   0x76f5573e, 0xf13a, 0x40f5,
   { 0xb2, 0x97, 0x81, 0xce, 0x9e, 0x18, 0x93, 0x3f }
};
static const GUID k_unknown_guid = {
   0x12345678, 0x9abc, 0xdef0,
   { 0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x88 }
};

struct fake_device {
   const void *const *vtbl;
   _Atomic ULONG ref;
   unsigned qi_calls;
};

static ULONG NPT_STDMETHODCALLTYPE
fake_dev_AddRef(void *self)
{
   struct fake_device *d = self;
   return atomic_fetch_add_explicit(&d->ref, 1, memory_order_relaxed) + 1;
}

static ULONG NPT_STDMETHODCALLTYPE
fake_dev_Release(void *self)
{
   struct fake_device *d = self;
   return atomic_fetch_sub_explicit(&d->ref, 1, memory_order_acq_rel) - 1;
}

static HRESULT NPT_STDMETHODCALLTYPE
fake_dev_QueryInterface(void *self, REFIID riid, void **ppv)
{
   struct fake_device *d = self;
   d->qi_calls++;
   if (!ppv)
      return NPT_E_POINTER;
   *ppv = NULL;
   if (riid && (memcmp(riid, &NPT_IID_IUnknown, sizeof(GUID)) == 0 ||
                memcmp(riid, &NPT_IID_ID3D12Device, sizeof(GUID)) == 0)) {
      fake_dev_AddRef(d);
      *ppv = d;
      return NPT_S_OK;
   }
   return NPT_E_NOINTERFACE;
}

static const void *const g_fake_dev_vtbl[3] = {
   (const void *)fake_dev_QueryInterface,
   (const void *)fake_dev_AddRef,
   (const void *)fake_dev_Release,
};

static unsigned g_create_device_calls;
static IUnknown *g_last_adapter;
static D3D_FEATURE_LEVEL g_last_fl;
static GUID g_last_iid;
static unsigned g_serialize_calls;
static unsigned g_deserialize_calls;
static UINT g_app_sdk_version;
static struct fake_device g_sentinel_dev;

static HRESULT
fake_create_device(IUnknown *adapter, D3D_FEATURE_LEVEL min_fl,
                   REFIID riid, void **pp_device)
{
   g_create_device_calls++;
   g_last_adapter = adapter;
   g_last_fl = min_fl;
   if (riid)
      g_last_iid = *riid;
   if (pp_device) {
      fake_dev_AddRef(&g_sentinel_dev);
      *pp_device = &g_sentinel_dev;
   }
   return NPT_S_OK;
}

static HRESULT
fake_serialize_rs(const D3D12_VERSIONED_ROOT_SIGNATURE_DESC *desc,
                  ID3DBlob **pp_blob, ID3DBlob **pp_error)
{
   g_serialize_calls++;
   if (pp_error)
      *pp_error = NULL;
   if (pp_blob)
      *pp_blob = (ID3DBlob *)(uintptr_t)(desc ? 0x1234u : 0u);
   return desc ? NPT_S_OK : NPT_E_INVALIDARG;
}

static HRESULT
fake_deserialize_rs(const void *src, SIZE_T size, REFIID riid,
                    void **pp_deserializer)
{
   (void)src;
   (void)size;
   (void)riid;
   g_deserialize_calls++;
   if (pp_deserializer)
      *pp_deserializer = NULL;
   return NPT_E_NOTIMPL;
}

static UINT
fake_query_app_sdk_version(void)
{
   return g_app_sdk_version;
}

static const struct npt_d3d12_sdk_ops g_ops = {
   .create_device = fake_create_device,
   .serialize_versioned_rs = fake_serialize_rs,
   .create_versioned_rs_deserializer = fake_deserialize_rs,
   .query_app_sdk_version = fake_query_app_sdk_version,
};

static void
reset_fakes(void)
{
   npt_d3d12_sdk_reset_for_test();
   g_create_device_calls = 0;
   g_last_adapter = NULL;
   g_last_fl = 0;
   memset(&g_last_iid, 0, sizeof(g_last_iid));
   g_serialize_calls = 0;
   g_deserialize_calls = 0;
   g_app_sdk_version = 0;
   g_sentinel_dev.vtbl = g_fake_dev_vtbl;
   atomic_init(&g_sentinel_dev.ref, 1);
   g_sentinel_dev.qi_calls = 0;
}

static void
test_sdk_configuration_and_factory(void)
{
   reset_fakes();

   void *out = (void *)(uintptr_t)0xdeadbeefu;
   CHECK(npt_d3d12_sdk_get_interface(&g_ops, &k_unknown_guid,
                                     &NPT_IID_IUnknown, &out) ==
         NPT_E_NOINTERFACE);
   CHECK(out == NULL);

   CHECK(npt_d3d12_sdk_get_interface(&g_ops, &k_clsid_sdk_config,
                                     &NPT_IID_ID3D12SDKConfiguration, NULL) ==
         NPT_S_FALSE);
   CHECK(npt_d3d12_sdk_get_interface(&g_ops, &k_clsid_sdk_config,
                                     &k_unknown_guid, NULL) ==
         NPT_E_NOINTERFACE);
   CHECK(npt_d3d12_sdk_get_interface(&g_ops, &k_clsid_device_factory,
                                     &NPT_IID_ID3D12DeviceFactory, NULL) ==
         NPT_S_FALSE);

   CHECK(npt_d3d12_sdk_get_interface(&g_ops, &k_clsid_debug,
                                     &NPT_IID_IUnknown, NULL) ==
         NPT_DXGI_ERROR_SDK_COMPONENT_MISSING);

   void *cfg_raw = NULL;
   CHECK(npt_d3d12_sdk_get_interface(&g_ops, &k_clsid_sdk_config,
                                     &NPT_IID_ID3D12SDKConfiguration1,
                                     &cfg_raw) == NPT_S_OK);
   CHECK(cfg_raw != NULL);
   const struct npt_id3d12sdkconfiguration1_client_vtbl *cfg_vt =
      *(const struct npt_id3d12sdkconfiguration1_client_vtbl **)cfg_raw;

   void *cfg0 = NULL;
   CHECK(cfg_vt->QueryInterface(cfg_raw, &NPT_IID_ID3D12SDKConfiguration,
                                &cfg0) == NPT_S_OK);
   CHECK(cfg0 == cfg_raw);
   CHECK(cfg_vt->Release(cfg0) == 1);

   CHECK(cfg_vt->SetSDKVersion(cfg_raw, 616, (const CHAR *)".\\D3D12\\") ==
         NPT_S_OK);
   cfg_vt->FreeUnusedSDKs(cfg_raw);

   void *fac_raw = NULL;
   CHECK(cfg_vt->CreateDeviceFactory(cfg_raw, 620, (const CHAR *)".\\D3D12\\",
                                     &NPT_IID_ID3D12DeviceFactory,
                                     &fac_raw) == NPT_S_OK);
   CHECK(fac_raw != NULL);
   const struct npt_id3d12devicefactory_client_vtbl *fac_vt =
      *(const struct npt_id3d12devicefactory_client_vtbl **)fac_raw;

   CHECK(fac_vt->GetFlags(fac_raw) == D3D12_DEVICE_FACTORY_FLAG_NONE);
   CHECK(fac_vt->SetFlags(
            fac_raw, D3D12_DEVICE_FACTORY_FLAG_ALLOW_RETURNING_EXISTING_DEVICE) ==
         NPT_S_OK);
   CHECK(fac_vt->GetFlags(fac_raw) ==
         D3D12_DEVICE_FACTORY_FLAG_ALLOW_RETURNING_EXISTING_DEVICE);
   CHECK(fac_vt->ApplyToGlobalState(fac_raw) == NPT_S_OK);

   /* Dual-interface QI symmetry and COM identity on factory <-> configuration. */
   void *devcfg_raw = NULL;
   CHECK(fac_vt->QueryInterface(fac_raw, &NPT_IID_ID3D12DeviceConfiguration1,
                                &devcfg_raw) == NPT_S_OK);
   CHECK(devcfg_raw != NULL && devcfg_raw != fac_raw);
   const struct npt_id3d12deviceconfiguration1_client_vtbl *devcfg_vt =
      *(const struct npt_id3d12deviceconfiguration1_client_vtbl **)devcfg_raw;

   void *unk_a = NULL, *unk_b = NULL, *fac_back = NULL;
   CHECK(fac_vt->QueryInterface(fac_raw, &NPT_IID_IUnknown, &unk_a) == NPT_S_OK);
   CHECK(devcfg_vt->QueryInterface(devcfg_raw, &NPT_IID_IUnknown, &unk_b) ==
         NPT_S_OK);
   CHECK(unk_a == unk_b);
   CHECK(devcfg_vt->QueryInterface(devcfg_raw, &NPT_IID_ID3D12DeviceFactory,
                                   &fac_back) == NPT_S_OK);
   CHECK(fac_back == fac_raw);
   fac_vt->Release(unk_a);
   fac_vt->Release(unk_b);
   fac_vt->Release(fac_back);

   D3D12_DEVICE_CONFIGURATION_DESC desc;
   CHECK(devcfg_vt->GetDesc(devcfg_raw, &desc) == &desc);
   CHECK(desc.SDKVersion == 620);
   CHECK(desc.NumEnabledExperimentalFeatures == 0);

   /* Experimental shader models enablement flows to GetDesc + getter. */
   CHECK(fac_vt->EnableExperimentalFeatures(fac_raw, 1, &k_unknown_guid,
                                            NULL, NULL) == NPT_E_NOINTERFACE);
   CHECK(fac_vt->EnableExperimentalFeatures(fac_raw, 1, &k_exp_shader_models,
                                            NULL, NULL) == NPT_S_OK);
   CHECK(devcfg_vt->GetDesc(devcfg_raw, &desc) == &desc);
   CHECK(desc.NumEnabledExperimentalFeatures == 1);
   GUID enabled[1];
   CHECK(devcfg_vt->GetEnabledExperimentalFeatures(devcfg_raw, enabled, 0) ==
         NPT_E_INVALIDARG);
   CHECK(devcfg_vt->GetEnabledExperimentalFeatures(devcfg_raw, enabled, 1) ==
         NPT_S_OK);
   CHECK(memcmp(&enabled[0], &k_exp_shader_models, sizeof(GUID)) == 0);

   /* Root signature serialization routes through ops. */
   D3D12_VERSIONED_ROOT_SIGNATURE_DESC rs_desc;
   memset(&rs_desc, 0, sizeof(rs_desc));
   ID3DBlob *blob = NULL;
   CHECK(devcfg_vt->SerializeVersionedRootSignature(devcfg_raw, &rs_desc,
                                                    &blob, NULL) == NPT_S_OK);
   CHECK(blob != NULL && g_serialize_calls == 1);
   void *deser = (void *)1;
   CHECK(devcfg_vt->CreateVersionedRootSignatureDeserializer(
            devcfg_raw, &rs_desc, sizeof(rs_desc), &NPT_IID_IUnknown, &deser) ==
         NPT_E_NOTIMPL);
   CHECK(deser == NULL && g_deserialize_calls == 1);
   deser = (void *)1;
   CHECK(devcfg_vt->CreateVersionedRootSignatureDeserializerFromSubobjectInLibrary(
            devcfg_raw, &rs_desc, sizeof(rs_desc), NULL, &NPT_IID_IUnknown,
            &deser) == NPT_E_NOTIMPL);
   CHECK(deser == NULL);

   /* CreateDevice delegates to ops.create_device. */
   IUnknown *fake_adapter = (IUnknown *)(uintptr_t)0x4242u;
   void *created_dev = NULL;
   CHECK(fac_vt->CreateDevice(fac_raw, fake_adapter, D3D_FEATURE_LEVEL_12_0,
                              &NPT_IID_ID3D12Device, &created_dev) == NPT_S_OK);
   CHECK(g_create_device_calls == 1);
   CHECK(g_last_adapter == fake_adapter);
   CHECK(g_last_fl == D3D_FEATURE_LEVEL_12_0);
   CHECK(memcmp(&g_last_iid, &NPT_IID_ID3D12Device, sizeof(GUID)) == 0);
   CHECK(created_dev == &g_sentinel_dev);
   fake_dev_Release(created_dev);

   /* GetConfigurationInterface can fetch DRED and SDKConfiguration. */
   void *dred_raw = NULL;
   CHECK(fac_vt->GetConfigurationInterface(
            fac_raw, &k_clsid_dred,
            &NPT_IID_ID3D12DeviceRemovedExtendedDataSettings2, &dred_raw) ==
         NPT_S_OK);
   CHECK(dred_raw != NULL);
   const struct npt_id3d12deviceremovedextendeddatasettings2_client_vtbl *dred_vt =
      *(const struct npt_id3d12deviceremovedextendeddatasettings2_client_vtbl **)dred_raw;
   dred_vt->SetAutoBreadcrumbsEnablement(dred_raw, D3D12_DRED_ENABLEMENT_FORCED_ON);
   dred_vt->SetPageFaultEnablement(dred_raw, D3D12_DRED_ENABLEMENT_FORCED_ON);
   dred_vt->SetWatsonDumpEnablement(dred_raw, D3D12_DRED_ENABLEMENT_FORCED_OFF);
   dred_vt->SetBreadcrumbContextEnablement(dred_raw, D3D12_DRED_ENABLEMENT_FORCED_ON);
   dred_vt->UseMarkersOnlyAutoBreadcrumbs(dred_raw, 1);
   CHECK(dred_vt->Release(dred_raw) == 0);

   /* A fresh factory via CLSID_D3D12DeviceFactory inherits global state via InitializeFromGlobalState. */
   void *fac2_raw = NULL;
   CHECK(npt_d3d12_sdk_get_interface(&g_ops, &k_clsid_device_factory,
                                     &NPT_IID_ID3D12DeviceFactory,
                                     &fac2_raw) == NPT_S_OK);
   const struct npt_id3d12devicefactory_client_vtbl *fac2_vt =
      *(const struct npt_id3d12devicefactory_client_vtbl **)fac2_raw;
   CHECK(fac2_vt->GetFlags(fac2_raw) == D3D12_DEVICE_FACTORY_FLAG_NONE);
   CHECK(fac2_vt->InitializeFromGlobalState(fac2_raw) == NPT_S_OK);
   CHECK(fac2_vt->GetFlags(fac2_raw) ==
         D3D12_DEVICE_FACTORY_FLAG_ALLOW_RETURNING_EXISTING_DEVICE);
   CHECK(fac2_vt->Release(fac2_raw) == 0);

   CHECK(devcfg_vt->Release(devcfg_raw) == 1);
   CHECK(fac_vt->Release(fac_raw) == 0);
   CHECK(cfg_vt->Release(cfg_raw) == 0);
}

static void
test_device_configuration_tearoff_and_app_version(void)
{
   reset_fakes();
   g_app_sdk_version = 621;

   /* Non-matching IID returns E_NOINTERFACE without touching owner refs. */
   void *out = (void *)1;
   CHECK(npt_d3d12_sdk_device_config_qi(&g_ops, &g_sentinel_dev,
                                        &NPT_IID_ID3D12Device, &out) ==
         NPT_E_NOINTERFACE);
   CHECK(atomic_load(&g_sentinel_dev.ref) == 1);

   void *cfg_raw = NULL;
   CHECK(npt_d3d12_sdk_device_config_qi(&g_ops, &g_sentinel_dev,
                                        &NPT_IID_ID3D12DeviceConfiguration,
                                        &cfg_raw) == NPT_S_OK);
   CHECK(cfg_raw != NULL);
   CHECK(atomic_load(&g_sentinel_dev.ref) == 2);

   const struct npt_id3d12deviceconfiguration1_client_vtbl *vt =
      *(const struct npt_id3d12deviceconfiguration1_client_vtbl **)cfg_raw;

   D3D12_DEVICE_CONFIGURATION_DESC desc;
   CHECK(vt->GetDesc(cfg_raw, &desc) == &desc);
   CHECK(desc.SDKVersion == 621);

   /* COM identity and QI symmetry back to owner device. */
   void *unk = NULL, *dev = NULL;
   CHECK(vt->QueryInterface(cfg_raw, &NPT_IID_IUnknown, &unk) == NPT_S_OK);
   CHECK(unk == &g_sentinel_dev);
   fake_dev_Release(unk);

   CHECK(vt->QueryInterface(cfg_raw, &NPT_IID_ID3D12Device, &dev) == NPT_S_OK);
   CHECK(dev == &g_sentinel_dev);
   fake_dev_Release(dev);

   CHECK(vt->Release(cfg_raw) == 0);
   CHECK(atomic_load(&g_sentinel_dev.ref) == 1);

   /* Top-level experimental features check. */
   CHECK(npt_d3d12_sdk_enable_experimental_features(0, NULL, NULL, NULL) ==
         NPT_S_OK);
   CHECK(npt_d3d12_sdk_enable_experimental_features(1, NULL, NULL, NULL) ==
         NPT_E_INVALIDARG);
   CHECK(npt_d3d12_sdk_enable_experimental_features(1, &k_unknown_guid, NULL,
                                                    NULL) == NPT_E_NOINTERFACE);
   CHECK(npt_d3d12_sdk_enable_experimental_features(1, &k_exp_shader_models,
                                                    NULL, NULL) == NPT_S_OK);
}

int
main(void)
{
   test_sdk_configuration_and_factory();
   test_device_configuration_tearoff_and_app_version();
   printf("d3d12_sdk_test: PASS\n");
   return 0;
}
