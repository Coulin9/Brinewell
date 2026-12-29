/* Copyright 2026 Turing Software LLC
 * SPDX-License-Identifier: MIT
 */
#define COBJMACROS
#include "../npt_object.h"
#include <initguid.h>
#include <d3d12.h>
#include <dxgi1_2.h>

#define CHECK(expr) do { \
   if (!(expr)) { \
      fprintf(stderr, "%s:%d: CHECK(%s) failed\n", __FILE__, __LINE__, #expr); \
      return 1; \
   } \
} while (0)

/* Overlays look for a DIRECT queue at pointer-aligned offsets in the first
 * 4 KiB. Only scan the known live wrapper prefix, never adjacent allocations. */
static bool
has_inline_queue(const IDXGISwapChain1 *chain, ID3D12CommandQueue *queue)
{
   const size_t prefix = sizeof(*chain) + sizeof(struct npt_object);
   for (size_t i = 0; i + sizeof(queue) <= prefix && i < 0x1000; i += sizeof(queue)) {
      ID3D12CommandQueue *candidate;
      memcpy(&candidate, (const unsigned char *)chain + i, sizeof(candidate));
      if (candidate == queue)
         return true;
   }
   return false;
}

int
main(void)
{
   ID3D12Device *device;
   ID3D12CommandQueue *queue;
   IDXGIFactory2 *factory;
   IDXGISwapChain1 *chain;
   HWND hwnd = CreateWindowExW(0, L"STATIC", L"queue test", WS_POPUP,
                               0, 0, 64, 64, NULL, NULL, NULL, NULL);
   CHECK(hwnd);
   CHECK(SUCCEEDED(D3D12CreateDevice(NULL, D3D_FEATURE_LEVEL_11_0,
                                      &IID_ID3D12Device, (void **)&device)));
   D3D12_COMMAND_QUEUE_DESC qd = { .Type = D3D12_COMMAND_LIST_TYPE_DIRECT };
   CHECK(SUCCEEDED(ID3D12Device_CreateCommandQueue(device, &qd,
                   &IID_ID3D12CommandQueue, (void **)&queue)));
   CHECK(SUCCEEDED(CreateDXGIFactory1(&IID_IDXGIFactory2, (void **)&factory)));
   DXGI_SWAP_CHAIN_DESC1 desc = {
      .Width = 64, .Height = 64, .Format = DXGI_FORMAT_R8G8B8A8_UNORM,
      .SampleDesc.Count = 1, .BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT,
      .BufferCount = 2, .SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD,
   };

   /* Neptune's npt_object immediately follows the COM vtable pointer. */
   const struct npt_object *obj = (const void *)(queue + 1);
   uint32_t pub = atomic_load(&obj->pub_ref), priv = atomic_load(&obj->priv_ref);
   CHECK(SUCCEEDED(IDXGIFactory2_CreateSwapChainForHwnd(factory, (IUnknown *)queue,
                   hwnd, &desc, NULL, NULL, &chain)));
   CHECK(has_inline_queue(chain, queue));
   CHECK(atomic_load(&obj->priv_ref) > priv);
   CHECK(IDXGISwapChain1_Release(chain) == 0);
   CHECK(atomic_load(&obj->pub_ref) == pub);
   CHECK(atomic_load(&obj->priv_ref) == priv);
   CHECK(ID3D12CommandQueue_Release(queue) == 0);
   IDXGIFactory2_Release(factory);
   ID3D12Device_Release(device);
   DestroyWindow(hwnd);
   puts("NPT_SWAPCHAIN_QUEUE_TEST: PASS");
   return 0;
}
