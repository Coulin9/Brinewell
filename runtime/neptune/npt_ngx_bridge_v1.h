/*
 * Copyright 2026 Turing Software LLC
 * SPDX-License-Identifier: MIT
 *
 * Private in-process bridge between the guest NGX shims (nvngx.dll,
 * nvapi64.dll) and the Neptune COM wrappers that own the host objects.
 * A wrapper hands out this interface from QueryInterface under the
 * private IID only; it is a guest-local tear-off, never a wire object.
 * Interface versioning is the IID itself.
 *
 * The header is self-contained on purpose: nvngx.dll is built without
 * the npt_* sources, so nothing here may name their types.
 */

#ifndef NPT_NGX_BRIDGE_V1_H
#define NPT_NGX_BRIDGE_V1_H

#include <stddef.h>
#include <stdint.h>

#if defined(_WIN32)
#include <windows.h>
#define NPT_SR_METHODCALLTYPE __stdcall
typedef HRESULT NPT_SR_HRESULT;
#else
#define NPT_SR_METHODCALLTYPE
typedef int32_t NPT_SR_HRESULT;
#endif

/* Plain 16-byte GUID so this header needs no COM headers. */
typedef struct NptSrGuid {
   uint8_t bytes[16];
} NptSrGuid;

/* {7ec368f5-2e66-4b9f-9e97-cff40bb92c81} */
static const NptSrGuid NPT_SR_IID_NGX_BRIDGE_V1 = {
   {0xf5, 0x68, 0xc3, 0x7e, 0x66, 0x2e, 0x9f, 0x4b,
    0x9e, 0x97, 0xcf, 0xf4, 0x0b, 0xb9, 0x2c, 0x81}};

/* {7ec368f6-2e66-4b9f-9e97-cff40bb92c81} */
static const NptSrGuid NPT_SR_IID_NGX_BRIDGE_V2 = {
   {0xf6, 0x68, 0xc3, 0x7e, 0x66, 0x2e, 0x9f, 0x4b,
    0x9e, 0x97, 0xcf, 0xf4, 0x0b, 0xb9, 0x2c, 0x81}};

/* {00000000-0000-0000-c000-000000000046} */
static const NptSrGuid NPT_SR_IID_IUNKNOWN = {
   {0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0xc0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x46}};

#define NPT_SR_S_OK          ((NPT_SR_HRESULT)0x00000000)
#define NPT_SR_E_NOINTERFACE ((NPT_SR_HRESULT)(int32_t)0x80004002)
#define NPT_SR_E_POINTER     ((NPT_SR_HRESULT)(int32_t)0x80004003)

/* Method results mirror the subgroup-8 wire reply codes. */
#define NPT_SR_RESULT_SUCCESS           1u
#define NPT_SR_RESULT_FAIL              0xBAD00000u
#define NPT_SR_RESULT_NOT_SUPPORTED     0xBAD00001u
#define NPT_SR_RESULT_INVALID_PARAMETER 0xBAD00005u

/* Guest-local sentinel: no valid reply arrived (transport lost, short
 * or mismatched reply), so the remote effect of the command is unknown.
 * Never appears on the wire. */
#define NPT_SR_RESULT_TRANSPORT_LOST  0x0bad00ffu

/* GetRef `kind` values. */
enum NptSrBridgeKind {
   NPT_SR_KIND_ADAPTER  = 1,
   NPT_SR_KIND_DEVICE   = 2,
   NPT_SR_KIND_LIST     = 3,
   NPT_SR_KIND_RESOURCE = 4,
   NPT_NGX_BRIDGE_KIND_D3D11_DEVICE = 5,
   NPT_NGX_BRIDGE_KIND_D3D11_CONTEXT = 6,
   NPT_NGX_BRIDGE_KIND_D3D11_RESOURCE = 7,
};

typedef struct NptSrCreateV1 {
   uint32_t in_w;
   uint32_t in_h;
   uint32_t out_w;
   uint32_t out_h;
   int32_t  quality;
   uint32_t flags;
} NptSrCreateV1;

typedef struct NptSrEvalIdsV1 {
   /* Neptune COM object ids of the resources; exposure 0 = absent. */
   uint64_t color;
   uint64_t output;
   uint64_t depth;
   uint64_t motion;
   uint64_t exposure;
   uint32_t render_w;
   uint32_t render_h;
   float    jitter_x;
   float    jitter_y;
   float    mv_scale_x;
   float    mv_scale_y;
   float    pre_exposure; /* 0 is normalized to 1 */
   uint32_t reset;
} NptSrEvalIdsV1;

/* FG value objects contain no transport-private types. */
typedef struct NptFgSubrectV1 {
   uint32_t base_x, base_y, width, height;
} NptFgSubrectV1;

typedef struct NptFgCreateV1 {
   uint32_t width, height, backbuffer_format, create_flags;
} NptFgCreateV1;

typedef struct NptFgEvalIdsV1 {
   uint64_t backbuffer, mvecs, depth, output_interpolated;
   uint64_t output_real, hudless, bidir_distortion;
   uint32_t present_flags;
   int32_t reset, depth_inverted, run_lowres_mvec_pass, bidir_is_low_precision;
   uint32_t eval_flags, ui_subrect_w, ui_subrect_h;
   NptFgSubrectV1 backbuffer_subrect, depth_subrect, mvecs_subrect;
   NptFgSubrectV1 bidir_subrect, hudless_subrect;
   float camera_near, camera_far, camera_fov, camera_aspect;
   float mvec_scale_x, mvec_scale_y, jitter_x, jitter_y, bidir_bias, bidir_scale;
   float camera_right[3], camera_up[3], camera_fwd[3], camera_pos[3];
   float camera_view_to_clip[16];
} NptFgEvalIdsV1;

#define NPT_NGX_FG_HAS_OUTPUT_REAL      (1u << 0)
#define NPT_NGX_FG_HAS_HUDLESS          (1u << 1)
#define NPT_NGX_FG_HAS_BIDIR_DISTORTION (1u << 2)
#define NPT_NGX_FG_HAS_CAMERA_MATRIX    (1u << 3)
#define NPT_NGX_FG_HAS_CAMERA_VECTORS   (1u << 4)
#define NPT_NGX_FG_HAS_BIDIR_SCALARS    (1u << 5)
#define NPT_NGX_FG_HAS_UI_SUBRECT       (1u << 6)

typedef struct NptNgxBridgeV1 NptNgxBridgeV1;

typedef struct NptNgxBridgeV1Vtbl {
   NPT_SR_HRESULT (NPT_SR_METHODCALLTYPE *QueryInterface)(
      NptNgxBridgeV1 *self, const NptSrGuid *riid, void **out);
   uint32_t (NPT_SR_METHODCALLTYPE *AddRef)(NptNgxBridgeV1 *self);
   uint32_t (NPT_SR_METHODCALLTYPE *Release)(NptNgxBridgeV1 *self);

   /* Always available.  `context_cookie` identifies the owning
    * transport context within this process (same cookie = same
    * context); `object_id` is the underlying object's Neptune COM id. */
   NPT_SR_HRESULT (NPT_SR_METHODCALLTYPE *GetRef)(
      NptNgxBridgeV1 *self, uint32_t *kind, uintptr_t *context_cookie,
      uint64_t *object_id);

   /* Adapter only: NPT_SR_RESULT_* and the capability bit set. */
   uint32_t (NPT_SR_METHODCALLTYPE *Caps)(NptNgxBridgeV1 *self,
                                        uint32_t *sr);

   /* Device only. */
   uint32_t (NPT_SR_METHODCALLTYPE *Init)(NptNgxBridgeV1 *self,
                                        uint64_t application_id,
                                        uint32_t sdk_version);

   /* List only, and only while the list is recording.  device_id is
    * the session device's COM id (from its own bridge GetRef). */
   uint32_t (NPT_SR_METHODCALLTYPE *Create)(NptNgxBridgeV1 *self,
                                          uint64_t device_id,
                                          const NptSrCreateV1 *p,
                                          uint64_t *token);
   uint32_t (NPT_SR_METHODCALLTYPE *Eval)(NptNgxBridgeV1 *self,
                                        uint64_t token,
                                        const NptSrEvalIdsV1 *p);

   /* Device only. */
   uint32_t (NPT_SR_METHODCALLTYPE *ReleaseFeature)(NptNgxBridgeV1 *self,
                                                  uint64_t token);
   uint32_t (NPT_SR_METHODCALLTYPE *Shutdown)(NptNgxBridgeV1 *self);

} NptNgxBridgeV1Vtbl;

struct NptNgxBridgeV1 {
   const NptNgxBridgeV1Vtbl *lpVtbl;
};

/* V2 keeps the V1 method prefix unchanged and adds FG methods. */
typedef struct NptNgxBridgeV2 NptNgxBridgeV2;
typedef struct NptNgxBridgeV2Vtbl {
   NPT_SR_HRESULT (NPT_SR_METHODCALLTYPE *QueryInterface)(
      NptNgxBridgeV1 *self, const NptSrGuid *riid, void **out);
   uint32_t (NPT_SR_METHODCALLTYPE *AddRef)(NptNgxBridgeV1 *self);
   uint32_t (NPT_SR_METHODCALLTYPE *Release)(NptNgxBridgeV1 *self);

   /* Always available.  `context_cookie` identifies the owning
    * transport context within this process (same cookie = same
    * context); `object_id` is the underlying object's Neptune COM id. */
   NPT_SR_HRESULT (NPT_SR_METHODCALLTYPE *GetRef)(
      NptNgxBridgeV1 *self, uint32_t *kind, uintptr_t *context_cookie,
      uint64_t *object_id);

   /* Adapter only: NPT_SR_RESULT_* and the capability bit set. */
   uint32_t (NPT_SR_METHODCALLTYPE *Caps)(NptNgxBridgeV1 *self,
                                        uint32_t *sr);

   /* Device only. */
   uint32_t (NPT_SR_METHODCALLTYPE *Init)(NptNgxBridgeV1 *self,
                                        uint64_t application_id,
                                        uint32_t sdk_version);

   /* List only, and only while the list is recording.  device_id is
    * the session device's COM id (from its own bridge GetRef). */
   uint32_t (NPT_SR_METHODCALLTYPE *Create)(NptNgxBridgeV1 *self,
                                          uint64_t device_id,
                                          const NptSrCreateV1 *p,
                                          uint64_t *token);
   uint32_t (NPT_SR_METHODCALLTYPE *Eval)(NptNgxBridgeV1 *self,
                                        uint64_t token,
                                        const NptSrEvalIdsV1 *p);

   /* Device only. */
   uint32_t (NPT_SR_METHODCALLTYPE *ReleaseFeature)(NptNgxBridgeV1 *self,
                                                  uint64_t token);
   uint32_t (NPT_SR_METHODCALLTYPE *Shutdown)(NptNgxBridgeV1 *self);

   uint32_t (NPT_SR_METHODCALLTYPE *CreateFg)(NptNgxBridgeV1 *self,
                                              uint64_t device_id,
                                              const NptFgCreateV1 *p,
                                              uint64_t *token);
   uint32_t (NPT_SR_METHODCALLTYPE *EvalFg)(NptNgxBridgeV1 *self,
                                            uint64_t token,
                                            const NptFgEvalIdsV1 *p);
} NptNgxBridgeV2Vtbl;
struct NptNgxBridgeV2 {
   const NptNgxBridgeV2Vtbl *lpVtbl;
};

#endif /* NPT_NGX_BRIDGE_V1_H */
