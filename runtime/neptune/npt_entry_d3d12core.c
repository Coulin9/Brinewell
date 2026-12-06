/*
 * Copyright 2026 Turing Software LLC
 * SPDX-License-Identifier: MIT
 *
 * Companion d3d12core.dll runtime shim backed by d3d12.dll.  Keeps d3d12.dll
 * free of any static import on d3d12core.dll (avoiding loader failures when a
 * game ships Microsoft's D3D12Core.dll in its application directory) while
 * providing a real system32 d3d12core.dll with Agility SDK version metadata,
 * the D3D12SDKVersion data export, and D3D12GetInterface forwarding.
 */

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <unknwn.h>

/* Keep in sync with NPT_D3D12_DEFAULT_SDK_VERSION in npt_d3d12_sdk.h. */
__declspec(dllexport) extern const UINT D3D12SDKVersion;
const UINT D3D12SDKVersion = 619u;

__declspec(dllimport) HRESULT WINAPI D3D12GetInterface(
   REFCLSID rclsid, REFIID riid, void **ppvDebug);

HRESULT WINAPI npt_core_D3D12GetInterface(
   REFCLSID rclsid, REFIID riid, void **ppvDebug);

HRESULT WINAPI
npt_core_D3D12GetInterface(REFCLSID rclsid, REFIID riid, void **ppvDebug)
{
   return D3D12GetInterface(rclsid, riid, ppvDebug);
}
