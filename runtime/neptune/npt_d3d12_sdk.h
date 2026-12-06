/*
 * Copyright 2026 Turing Software LLC
 * SPDX-License-Identifier: MIT
 *
 * Guest-local Direct3D 12 Agility SDK configuration and factory interfaces:
 *  - D3D12GetInterface (CLSID_D3D12SDKConfiguration, CLSID_D3D12DeviceFactory,
 *    CLSID_D3D12DeviceRemovedExtendedData)
 *  - ID3D12SDKConfiguration / ID3D12SDKConfiguration1
 *  - ID3D12DeviceFactory (with QI to ID3D12DeviceConfiguration{,1})
 *  - ID3D12DeviceConfiguration / ID3D12DeviceConfiguration1 tear-off for
 *    ID3D12Device wrappers
 *  - ID3D12DeviceRemovedExtendedDataSettings{,1,2}
 */

#ifndef NPT_D3D12_SDK_H
#define NPT_D3D12_SDK_H

#include "neptune-protocol/npt_protocol_defs.h"
#include "neptune-protocol/npt_protocol_directx_types.h"

/* Baseline Agility SDK version advertised when the application does not
 * request a newer one via SetSDKVersion, CreateDeviceFactory, or an exported
 * D3D12SDKVersion symbol.  Keep in sync with D3D12SDKVersion in
 * npt_entry_d3d12core.c. */
#define NPT_D3D12_DEFAULT_SDK_VERSION 619u

struct npt_d3d12_sdk_ops {
   HRESULT (*create_device)(IUnknown *adapter, D3D_FEATURE_LEVEL min_fl,
                            REFIID riid, void **pp_device);
   HRESULT (*serialize_versioned_rs)(
      const D3D12_VERSIONED_ROOT_SIGNATURE_DESC *desc,
      ID3DBlob **pp_blob, ID3DBlob **pp_error);
   HRESULT (*create_versioned_rs_deserializer)(
      const void *src, SIZE_T size, REFIID riid, void **pp_deserializer);
   UINT (*query_app_sdk_version)(void);
};

HRESULT npt_d3d12_sdk_get_interface(const struct npt_d3d12_sdk_ops *ops,
                                    REFIID rclsid, REFIID riid, void **ppv);

HRESULT npt_d3d12_sdk_enable_experimental_features(
   UINT num_features, const IID *iids,
   void *config_structs, UINT *config_struct_sizes);

HRESULT npt_d3d12_sdk_device_config_qi(const struct npt_d3d12_sdk_ops *ops,
                                       void *owner_device, REFIID riid,
                                       void **ppv);

void npt_d3d12_sdk_reset_for_test(void);

#endif /* NPT_D3D12_SDK_H */
