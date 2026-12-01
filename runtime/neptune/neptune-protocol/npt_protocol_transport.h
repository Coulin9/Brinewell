/*
 * Copyright 2026 Turing Software LLC
 * SPDX-License-Identifier: MIT
 *
 * Transport (group 0) command numbers and structs.  Group 0 is not
 * covered by the protocol generator; the wire format reuses
 * npt_command_header and bodies are cast-directly C structs.
 *
 * Hand-written and shipped verbatim beside the generated headers, so the
 * guest and the host compile the same definitions.
 *
 * cmd_type layout for group 0: bits 23:16 = subgroup id, bits 15:0 =
 * method id within the subgroup. */

#ifndef NPT_PROTOCOL_TRANSPORT_H
#define NPT_PROTOCOL_TRANSPORT_H

#include "npt_protocol_defs.h"

#include <math.h>
#include <stdbool.h>
#include <stddef.h>
#include <string.h>

#define NPT_TRANSPORT_GROUP 0u

/* Subgroup ids -- bits 23:16 of cmd_type. */
#define NPT_TRANSPORT_SUBGROUP_CORE     0u  /* reply-stream setup           */
#define NPT_TRANSPORT_SUBGROUP_RING     1u  /* ring lifecycle + sync        */
#define NPT_TRANSPORT_SUBGROUP_COM      2u  /* IUnknown lifetime + QI       */
#define NPT_TRANSPORT_SUBGROUP_RESOURCE 3u  /* Map/Unmap/Update/cmd-stream  */
#define NPT_TRANSPORT_SUBGROUP_SHARED   4u  /* shared / presentable textures*/
#define NPT_TRANSPORT_SUBGROUP_EVENT    5u  /* Win32 event bridge           */
#define NPT_TRANSPORT_SUBGROUP_FEEDBACK 6u  /* shmem feedback (query, fence)*/
#define NPT_TRANSPORT_SUBGROUP_DESC     7u  /* batched descriptor writes    */
#define NPT_TRANSPORT_SUBGROUP_NGX      8u  /* NGX super-resolution         */

#define NPT_TRANSPORT_CMD_TYPE(subgroup, method) \
   NPT_CMD_TYPE_TOPLEVEL(NPT_TRANSPORT_GROUP, \
      (((uint32_t)(subgroup) & 0xFFu) << 16) | \
      ((uint32_t)(method) & 0xFFFFu))

static inline uint32_t
npt_transport_subgroup(const struct npt_command_header *hdr)
{
   return (hdr->cmd_type >> 16) & 0xFFu;
}

static inline uint32_t
npt_transport_method(const struct npt_command_header *hdr)
{
   return hdr->cmd_type & 0xFFFFu;
}

/* ====================================================================== */
/* CORE                                                                   */
/* ====================================================================== */

#define NPT_TRANSPORT_CORE_SET_REPLY_STREAM 0u

struct npt_cmd_set_reply_stream {
   struct npt_command_header header;
   uint32_t res_id;
   uint32_t offset;
   uint32_t size;
   uint32_t pad;
};

/* ====================================================================== */
/* RING                                                                   */
/* ====================================================================== */

#define NPT_TRANSPORT_RING_CREATE          0u
#define NPT_TRANSPORT_RING_DESTROY         1u
#define NPT_TRANSPORT_RING_NOTIFY          2u
#define NPT_TRANSPORT_RING_WRITE_EXTRA     3u
#define NPT_TRANSPORT_RING_WAIT_SEQNO      4u
#define NPT_TRANSPORT_RING_SUBMIT_VQ_SEQNO 5u
#define NPT_TRANSPORT_RING_WAIT_VQ_SEQNO   6u
#define NPT_TRANSPORT_RING_WAIT_PEER       7u

/* Virtio timelines (ring_idx values) every Neptune context is created
 * with.  0 is the CPU timeline; Win32 event fences use the upper half,
 * from NPT_EVENT_RING_BASE.  Both ends size their per-timeline state from
 * these, so they cannot disagree on the split. */
#define NPT_MAX_TIMELINES   64u
#define NPT_EVENT_RING_BASE (NPT_MAX_TIMELINES / 2)

/* Ring status bits (host writes, guest reads).  ALIVE is OR-set by
 * the ring-monitor thread on opted-in rings; the guest watchdog
 * clears and re-checks to detect a wedged host. */
#define NPT_RING_STATUS_IDLE_BIT  (1u << 0)
#define NPT_RING_STATUS_FATAL_BIT (1u << 1)
#define NPT_RING_STATUS_ALIVE_BIT (1u << 2)
/* Bits 8..31 hold a heartbeat counter.  The host ticks it once when it
 * creates a ring with a monitor and the ring-monitor thread ticks it on
 * every report period after that, so the guest can tell a host worker
 * that is gone from one that has not reported yet: a counter that stands
 * still for several periods, zero included, is a dead worker.  Watching
 * the counter needs no read-modify-write on write-combining memory,
 * which faults under ARM and the x86 translators. */
#define NPT_RING_STATUS_HEARTBEAT_SHIFT 8u
#define NPT_RING_STATUS_HEARTBEAT_ONE   (1u << NPT_RING_STATUS_HEARTBEAT_SHIFT)

struct npt_cmd_create_ring {
   struct npt_command_header header;
   uint64_t ring_id;
   uint32_t res_id;
   uint32_t head_offset;
   uint32_t tail_offset;
   uint32_t status_offset;
   uint32_t buffer_offset;
   uint32_t buffer_size;
   uint32_t extra_offset;
   uint32_t extra_size;
   uint64_t idle_timeout;
   /* 0 = no monitor; nonzero starts (or tightens) a per-context
    * thread that OR-sets ALIVE every period_us. */
   uint32_t monitor_report_period_us;
   /* 0 = inherited priority; nonzero asks for setpriority()
    * (best-effort, may fail without CAP_SYS_NICE). */
   uint32_t priority_valid;
   int32_t  priority;
   /* Guest-chosen byte offset within the ring blob at which the host writes the
    * workaround-flags word; 0 = the guest does not want them.  The bits are
    * defined per side against the same wire values: npt_library.h on the host,
    * npt_workaround.h on the guest. */
   uint32_t workaround_offset;
};

struct npt_cmd_destroy_ring {
   struct npt_command_header header;
   uint64_t ring_id;
};

struct npt_cmd_notify_ring {
   struct npt_command_header header;
   uint64_t ring_id;
};

struct npt_cmd_write_ring_extra {
   struct npt_command_header header;
   uint64_t ring_id;
   uint32_t offset;
   uint32_t value;
};

/* Slow-path ring-seqno wait, after the guest's shmem-head spin
 * check misses.  Must dispatch from context, not the ring itself
 * (host rejects ring-origin to prevent self-wait deadlock). */
struct npt_cmd_wait_ring_seqno {
   struct npt_command_header header;
   uint64_t ring_id;
   uint32_t seqno;
   uint32_t pad;
};

/* Ring -> ring ordering edge.  Ring-origin only: the decoding ring
 * blocks until ring_id's published decode position (its head) reaches
 * seqno, then continues.  The guest emits it only for a seqno that was
 * already published on ring_id (its tail) when the edge was written,
 * which is what keeps every such wait satisfiable and the edge graph
 * acyclic: an edge can only point at bytes that were written before
 * it.  ring_id == the decoding ring is a guest bug (self-wait). */
struct npt_cmd_wait_peer_ring {
   struct npt_command_header header;
   uint64_t ring_id;
   uint32_t seqno;
   uint32_t pad;
};

/* Context → ring ordering primitive.  A submit_cmd-originated
 * command and a ring-originated command run on different host
 * threads, so "C_ring observes C_submit's effect" needs explicit
 * synchronisation:
 *
 *   After C_submit (context):
 *      seqno = ++counter;
 *      submit_cmd(SUBMIT_VQ_SEQNO{ring, seqno});
 *   Before C_ring (ring):
 *      ring_submit(WAIT_VQ_SEQNO{ring, seqno});
 *      ring_submit(C_ring);
 *
 * SUBMIT is context-only, WAIT is ring-only. */
struct npt_cmd_submit_virtqueue_seqno {
   struct npt_command_header header;
   uint64_t ring_id;
   uint32_t seqno;
   uint32_t pad;
};

struct npt_cmd_wait_virtqueue_seqno {
   struct npt_command_header header;
   uint64_t ring_id;
   uint32_t seqno;
   uint32_t pad;
};

/* ====================================================================== */
/* COM                                                                    */
/* ====================================================================== */

#define NPT_TRANSPORT_COM_RELEASE         0u
#define NPT_TRANSPORT_COM_QUERY_INTERFACE 1u

/* Sent when the guest wrapper refcount hits zero.  object_id lives in
 * header.object_id.  The payload names, for every OTHER ring of the
 * device, the position that ring had published when the release was
 * sent: uses of the object still undecoded on those rings sit at or
 * below it, and the host runs the release only once each ring has
 * decoded past its entry.  The guest supplies these because it reads
 * its own ring tails exactly, whereas the host sees them through its
 * cache with a lag.  Entries for a ring the host no longer has are
 * satisfied.  count is derived from cmd_size. */
struct npt_cmd_com_release_wait {
   uint64_t ring_id;
   uint32_t seqno;
   uint32_t pad;
};

struct npt_cmd_com_release {
   struct npt_command_header header;
   /* Followed by (cmd_size - sizeof(header)) / sizeof(struct
    * npt_cmd_com_release_wait) entries. */
};

/* Synchronous: the caller branches on E_NOINTERFACE to decide
 * whether the wrapper stays live.  Guest pre-allocates `guest_id`;
 * on success the host registers the returned interface under it. */
struct npt_cmd_com_query_interface {
   struct npt_command_header header;
   /* header.object_id = source object's guest id */
   GUID iid;
   uint64_t guest_id;
};

struct npt_cmd_com_query_interface_reply {
   struct npt_reply_header header;
   /* The id the interface is registered under (guest_id when the
    * object was new to this context, else the id already held for it),
    * the object's primary registration and its type; zero unless
    * cmd_return is S_OK. */
   struct npt_wire_object_ref ref;
};

/* ====================================================================== */
/* RESOURCE                                                               */
/* ====================================================================== */

#define NPT_TRANSPORT_RESOURCE_UPDATE                0u
#define NPT_TRANSPORT_RESOURCE_MAP                   1u
#define NPT_TRANSPORT_RESOURCE_UNMAP                 2u
#define NPT_TRANSPORT_RESOURCE_EXECUTE_CMD_STREAM    3u
#define NPT_TRANSPORT_RESOURCE_CREATE_HEAP_FROM_SHMEM 4u
#define NPT_TRANSPORT_RESOURCE_BIND_D3D11_BUFFER_SHMEM 5u
/* map_resource_reply.external_cookie when the Map landed on host memory. */
#define NPT_EXTERNAL_COOKIE_NONE 0xffffffffu

/* UpdateSubresource(1) wire path; also serves D3D11_SUBRESOURCE_DATA
 * pSysMem.  D3D12 WriteToSubresource has identical shape (same box
 * semantics, pitch fields, and payload trailer).  D3D12 dispatcher
 * calls ID3D12Resource::WriteToSubresource directly; D3D11 recovers
 * the device via ID3D11DeviceChild::GetDevice on the resource and
 * the immediate context via ID3D11Device::GetImmediateContext. */
struct npt_cmd_resource_update {
   struct npt_command_header header;
   /* header.object_id = host ID3D11Resource (D3D11) /
    *                    host ID3D12Resource (D3D12) */
   uint32_t subresource;
   uint32_t row_pitch;
   uint32_t depth_pitch;
   uint32_t byte_size;
   /* has_box == 0 ⇒ whole subresource, box_* ignored.  Buffer boxes:
    * top/front=0, bottom/back=1, (left,right) as byte offsets.
    * Texture boxes: standard six-dim. */
   uint32_t has_box;
   uint32_t box_left;
   uint32_t box_top;
   uint32_t box_front;
   uint32_t box_right;
   uint32_t box_bottom;
   uint32_t box_back;
   /* Explicit so the body has no implicit padding before context_id:
    * the host decodes the body apart from the header. */
   uint32_t pad;
   /* 0 = the device's immediate context.  Otherwise the host id of the
    * deferred ID3D11DeviceContext the update is recorded on, so it takes
    * effect when that context's command list executes.  D3D12 sends 0. */
   uint64_t context_id;
   /* followed by `byte_size` bytes of payload */
};

/* API-agnostic; the host dispatch translates to D3D11_MAP / D3D12. */
#define NPT_MAP_ACCESS_READ          0x1u
#define NPT_MAP_ACCESS_WRITE         0x2u
#define NPT_MAP_ACCESS_DISCARD       0x4u
#define NPT_MAP_ACCESS_NO_OVERWRITE  0x8u
#define NPT_MAP_ACCESS_PERSISTENT    0x10u /* D3D12: persistent map */
#define NPT_MAP_ACCESS_NO_GPU_SYNC   0x20u /* D3D12 */

/* Synchronous: the host Map can block on GPU sync; the guest
 * spin-waits on the ring head for the reply.
 * D3D11: context_id = ID3D11DeviceContext*, resource_id = ID3D11Resource*.
 * D3D12: context_id = 0, resource_id = ID3D12Resource*; read_range
 *        carries the D3D12_RANGE (0,0 = full resource). */
/* D3D12 range encoding: (begin == end == NPT_MAP_RANGE_NULL) means a
 * NULL D3D12_RANGE pointer ("may read / wrote everything"); anything
 * else is a literal {Begin, End} pair ({0,0} = empty range). */
#define NPT_MAP_RANGE_NULL (~0ull)

struct npt_cmd_map_resource {
   struct npt_command_header header;
   uint64_t context_id;       /* D3D11: ID3D11DeviceContext*; D3D12: 0 */
   uint64_t resource_id;
   uint32_t subresource;
   uint32_t access_flags;
   uint32_t api_map_flags;    /* D3D11_MAP_FLAG bitmask; D3D12: 0 */
   uint32_t shmem_res_id;
   uint64_t read_range_begin; /* D3D12: pReadRange->Begin (D3D11: ignored) */
   uint64_t read_range_end;
   /* Subresource byte count.  Host clamps memcpy to MIN(byte_size,
    * shmem size) to bound over-reads.  0 = use shmem size. */
   uint64_t byte_size;
   /* Texture-only extent of the mapped subresource in ROWS OF MEMORY
    * (block rows for the compressed formats, luma + chroma rows for
    * the planar ones) and depth slices.  When both are nonzero the
    * host sizes the mapped region as
    *   DepthPitch * (mip_depth - 1) + RowPitch * mip_rows
    * from the pitches D3D returned, clamped to byte_size and to the
    * shmem.  Required because the guest cannot know the backend's
    * pitches before the Map.  Buffer callers leave both 0. */
   uint32_t mip_rows;
   uint32_t mip_depth;
   /* Byte offset of the guest's slot window inside the shmem blob.
    * The map pool sub-allocates many resources from one blob, so a
    * READ prefill must land at the slot, not the blob base (a copy at
    * the base hands the caller garbage AND clobbers whichever
    * resource owns offset 0). */
   uint32_t shmem_offset;
   uint32_t pad;
};

struct npt_cmd_map_resource_reply {
   struct npt_reply_header header;
   /* header.cmd_return = HRESULT from Map */
   uint32_t row_pitch;
   uint32_t depth_pitch;
   uint32_t mapped_size;      /* 0 for persistent */
   /* D3D11: cookie of the guest shmem the Map landed on (bound with
    * RESOURCE_BIND_D3D11_BUFFER_SHMEM), so the guest writes it directly
    * and the UNMAP copies nothing; NPT_EXTERNAL_COOKIE_NONE otherwise. */
   uint32_t external_cookie;
};

/* Synchronous: guest must not submit Draws reading this resource until
 * the host has finished copying and unmapped. */
struct npt_cmd_unmap_resource {
   struct npt_command_header header;
   uint64_t context_id;         /* D3D11: ID3D11DeviceContext*; D3D12: 0 */
   uint64_t resource_id;
   uint32_t subresource;
   uint32_t shmem_res_id;
   uint64_t written_range_begin; /* D3D12 (D3D11: ignored) */
   uint64_t written_range_end;
   uint64_t byte_size;
   /* Nonzero = rename-ring path: host runs a fresh Map + memcpy +
    * Unmap here with no prior MAP_RESOURCE.  Zero = paired with a
    * prior MAP_RESOURCE. */
   uint32_t access_flags;
   /* Byte offset within shmem_res_id; single-region callers leave 0. */
   uint32_t shmem_offset;
};

struct npt_cmd_unmap_resource_reply {
   struct npt_reply_header header;
   /* header.cmd_return = 0 on success */
};

/* Indirect submission: the guest parks an oversized command in a
 * SHM blob and writes only this reference into the ring.
 * Fire-and-forget. */
struct npt_cmd_execute_command_stream {
   struct npt_command_header header;
   uint32_t res_id;
   uint32_t offset;
   uint32_t size;
   uint32_t pad;
};

/* Synchronous.  D3D12 persistently-mapped heap path: import the guest
 * SHM blob window [shmem_offset, shmem_offset + size) as an ID3D12Heap
 * registered under mint_heap_id.  shmem_offset must be page-aligned;
 * size is 64 KiB-aligned by the guest allocator.  heap_type/heap_flags
 * are the app's original values and informational here -- the guest
 * answers GetDesc / GetHeapProperties locally.  Reply: cmd_return =
 * HRESULT. */
struct npt_cmd_create_heap_from_shmem {
   struct npt_command_header header;
   /* header.object_id = guest device id */
   uint64_t mint_heap_id;
   uint32_t shmem_res_id;
   uint32_t shmem_offset;
   uint64_t size;
   uint32_t heap_type;    /* D3D12_HEAP_TYPE (app's) */
   uint32_t heap_flags;   /* D3D12_HEAP_FLAGS (app's) */
};

/* Synchronous.  Make a guest SHM blob the storage of one rename
 * allocation of a DYNAMIC ID3D11Buffer (header.object_id), tagged with
 * cookie; a later Map(WRITE_DISCARD) may rename onto it, and its reply
 * then carries the cookie.  byte_size is the buffer's ByteWidth; the blob
 * must cover it and be a multiple of the host page size.  The backend
 * keeps its own reference to the blob's memory, so the virtio resource
 * may be destroyed before the buffer.  Reply: cmd_return = HRESULT;
 * E_NOTIMPL from a backend without the capability. */
struct npt_cmd_bind_d3d11_buffer_shmem {
   struct npt_command_header header;
   /* header.object_id = guest ID3D11Buffer id */
   uint32_t shmem_res_id;
   uint32_t cookie;
   uint64_t byte_size;
   uint32_t reserved;     /* 0 */
   uint32_t pad;
};

struct npt_cmd_bind_d3d11_buffer_shmem_reply {
   struct npt_reply_header header;
};

struct npt_cmd_create_heap_from_shmem_reply {
   struct npt_reply_header header; /* header.cmd_return = HRESULT */
};

/* ====================================================================== */
/* SHARED                                                                 */
/* ====================================================================== */

/* Shared / presentable textures follow the Venus blob model: the
 * exporter's host texture is exported as a dmabuf and staged as a
 * pending blob under blob_id; the guest KMD claims it with
 * RESOURCE_CREATE_BLOB(HOST3D, blob_id), which binds a VM-global
 * virtio res_id to the dmabuf.  Cross-process consumers reach the
 * same storage by res_id: the guest KMD attaches the resource to the
 * consumer's context (the proxy forwards the fd into that worker) and
 * OPEN_RES imports it on the consumer's device.  fds never cross the
 * wire; texture metadata rides the WDDM allocation private data. */

#define NPT_TRANSPORT_SHARED_EXPORT_BLOB 0u
#define NPT_TRANSPORT_SHARED_OPEN_RES    1u

#define NPT_BLOB_EXPORT_MAX_PLANES 4

/* dmabuf-level export description, written by the host into the
 * exporter's shmem window and round-tripped (via guest-side WDDM
 * private data) into OPEN_RES.  No fd: the fd travels as the blob
 * resource itself. */
struct npt_blob_export_info {
   uint64_t modifier;         /* DRM format modifier of the export */
   uint64_t allocation_size;  /* exporter's memory object size */
   uint32_t plane_count;
   uint32_t texture_layout;   /* D3D11_TEXTURE_LAYOUT */
   struct {
      uint64_t offset;
      uint64_t pitch;
   } planes[NPT_BLOB_EXPORT_MAX_PLANES];
};

/* Synchronous.  Export the shared host texture in header.object_id as
 * a dmabuf and stage it as this context's pending blob under blob_id.
 * The host writes npt_blob_export_info at (data_res_id, data_off).
 * Must complete before the guest KMD's RESOURCE_CREATE_BLOB claims
 * blob_id (the guest orders this by waiting for the reply before
 * creating the WDDM allocation).  Reply: cmd_return = HRESULT. */
struct npt_cmd_shared_export_blob {
   struct npt_command_header header;
   uint64_t blob_id;
   uint32_t data_res_id;
   uint32_t data_off;
};

struct npt_cmd_shared_export_blob_reply {
   struct npt_reply_header header; /* header.cmd_return = HRESULT */
};

/* Synchronous.  Import the shared texture backed by virtio resource
 * res_id on the consumer device in header.object_id and register the
 * imported texture under mint_object_id.  The D3D11 description and
 * export info round-tripped through the exporter's WDDM allocation
 * private data.  The host waits (bounded) for res_id to arrive via
 * the proxy's attach-forwarding, which the guest KMD triggered when
 * the consumer opened the allocation.  Reply: cmd_return = HRESULT. */
struct npt_cmd_shared_open_res {
   struct npt_command_header header;
   uint64_t mint_object_id;
   uint32_t res_id;
   /* D3D11_TEXTURE2D_DESC of the exporter's texture. */
   uint32_t width;
   uint32_t height;
   uint32_t mip_levels;
   uint32_t array_size;
   uint32_t format;           /* DXGI_FORMAT */
   uint32_t sample_count;
   uint32_t usage;            /* D3D11_USAGE */
   uint32_t bind_flags;
   uint32_t cpu_access_flags;
   uint32_t misc_flags;
   /* Explicit pad: 11 uint32 fields follow the uint64 mint_object_id,
    * so export_info (uint64-first) needs 4 bytes to stay 8-aligned
    * without compiler-inserted padding. */
   uint32_t pad;
   struct npt_blob_export_info export_info;
};

struct npt_cmd_shared_open_res_reply {
   struct npt_reply_header header; /* header.cmd_return = HRESULT */
};

/* ====================================================================== */
/* EVENT                                                                  */
/* ====================================================================== */

#define NPT_TRANSPORT_EVENT_REGISTER  0u
#define NPT_TRANSPORT_EVENT_ARM_FENCE 1u
#define NPT_TRANSPORT_EVENT_RELEASE   2u
#define NPT_TRANSPORT_EVENT_GATE_WAIT 3u
#define NPT_TRANSPORT_EVENT_ARM_QUEUE 4u
/* Async, no payload, no reply: wakes the guest's queue-mode dispatcher.
 * The host publishes the sentinel token 0 (never a valid arm token) into
 * the completion queue and raises irq_pending, so a dispatcher sleeping
 * in COUNTER_WAIT exits its slice and can observe dispatch_join. */
#define NPT_TRANSPORT_EVENT_QUEUE_KICK 5u

/* Token = (uintptr_t) of the guest-side HANDLE. */
struct npt_cmd_register_event {
   struct npt_command_header header;
   uint64_t event_token;
};

/* Synchronous: tells the host the next submit_fence on ring_idx
 * should use this token's proxy eventfd as its sync source.  Sync
 * so the guest knows the pending-arm is installed before the
 * matching command submission. */
struct npt_cmd_arm_event_fence {
   struct npt_command_header header;
   uint64_t event_token;
   uint32_t ring_idx;
   uint32_t pad;
};

struct npt_cmd_arm_event_fence_reply {
   struct npt_reply_header header;
};

struct npt_cmd_release_event {
   struct npt_command_header header;
   uint64_t event_token;
};

/* Async, no reply: pairs the token's host event proxy with the next
 * submit_fence on ring_idx exactly like ARM_EVENT_FENCE, but on
 * retirement the host publishes the token into the context status
 * page's completion queue instead of the guest waiting on a
 * KMD-signalled fd.  ring_idx is required because pending arms pair
 * per-ring (see npt_cmd_arm_event_fence). */
struct npt_cmd_arm_event_queue {
   struct npt_command_header header;
   uint64_t event_token;
   uint32_t ring_idx;
   uint32_t pad;
};

/* Synchronous: monitored-fence gate wait (D3D12 DDI path).  The host
 * arms SetEventOnCompletion(fence, value) onto ring_idx's gate event and
 * installs the pending arm; the next submit_fence on ring_idx retires
 * only once the fence truly reaches value, re-checked on every wakeup.
 *
 * The gate event is per-ring and persistent rather than per-arm because
 * the host D3D library fires completions asynchronously against a handle
 * it captured at arm time: a single-use event closed at retirement would
 * hand its identity to whatever opens next.  The wakeup object has to
 * outlive any one arm, so correctness comes from the value check and
 * never from which event fired -- which also makes another gate's fire
 * landing here harmless. */
struct npt_cmd_gate_wait {
   struct npt_command_header header;
   uint64_t fence_id; /* npt object id of the (drain) fence */
   uint64_t value;
   uint32_t ring_idx;
   uint32_t pad;
};

struct npt_cmd_gate_wait_reply {
   struct npt_reply_header header;
};

/* ====================================================================== */
/* FEEDBACK                                                               */
/* ====================================================================== */

#define NPT_TRANSPORT_FEEDBACK_REGISTER_QUERY   0u
#define NPT_TRANSPORT_FEEDBACK_UNREGISTER_QUERY 1u
#define NPT_TRANSPORT_FEEDBACK_REGISTER_FENCE   2u

/* D3D11 query feedback.  Each query/predicate/counter has a 128-byte
 * shmem slot the host writes when a Begin/End cycle's result is
 * ready, so the guest's GetData reads locally instead of
 * round-tripping.
 *
 * No dedicated wire ops: guest's Begin override stamps the slot
 * version and clears the flag locally; host's End dispatch hook
 * tags the entry pending; host's idle-loop polls GetData(NO_FLUSH)
 * and on S_OK writes result + flag=1.  Guest's GetData S_FALSEs on
 * version mismatch or flag==0. */
#define NPT_QUERY_FEEDBACK_SLOT_SIZE     128u
#define NPT_QUERY_FEEDBACK_SLOT_RESULT   120u
#define NPT_QUERY_FEEDBACK_FLAG_READY    1u

struct npt_query_feedback_slot {
   /* Packed (version << 32 | flag): one 64-bit atomic so the guest
    * observes both fields consistently.  version is monotonic per
    * Begin; flag = NPT_QUERY_FEEDBACK_FLAG_READY. */
   _Atomic uint64_t state;
   uint8_t result[NPT_QUERY_FEEDBACK_SLOT_RESULT];
};

struct npt_cmd_register_query_feedback {
   struct npt_command_header header;
   /* header.object_id = guest query id */
   uint32_t fb_res_id;
   uint32_t fb_offset;
   uint32_t query_data_size;
   uint32_t pad;
};

struct npt_cmd_unregister_query_feedback {
   struct npt_command_header header;
   /* header.object_id = guest query id */
};

struct npt_cmd_query_begin {
   struct npt_command_header header;
   uint64_t ctx_id;          /* host ID3D11DeviceContext id */
   uint64_t query_id;        /* host ID3D11Asynchronous id */
   uint32_t version;
   uint32_t pad;
};

struct npt_cmd_query_end {
   struct npt_command_header header;
   uint64_t ctx_id;
   uint64_t query_id;
};

/* Fence feedback (D3D11 + D3D12).  Each registered fence gets a slot the
 * host publishes the latest observed completed value into, so the guest
 * reads it with an acquire load instead of a wire round trip.  The store
 * is a plain snapshot rather than a monotonic CAS because a D3D12 fence
 * may legally be rewound; a monotonic reader treats the slot as a lower
 * bound.  A slot still holding its seeded initial value means no Signal
 * has been observed yet.
 *
 * Unregistration piggybacks on COM_RELEASE and runs BEFORE the
 * IUnknown::Release, so the poll never touches a freed pointer. */
#define NPT_FENCE_FEEDBACK_SLOT_SIZE  16u

#define NPT_FENCE_FEEDBACK_API_D3D11  11u
#define NPT_FENCE_FEEDBACK_API_D3D12  12u

#define NPT_FENCE_FEEDBACK_FLAG_REWOUND 1u
#define NPT_FENCE_FEEDBACK_FLAG_LIVE 2u

struct npt_d3d11_fence_feedback_slot {
   _Atomic uint64_t completed_value;
   _Atomic uint64_t flags;
};

#define NPT_CONTEXT_STATUS_BLOB_ID   UINT64_C(0xFFFFFFFFFFFFFF01)
#define NPT_CONTEXT_STATUS_PAGE_SIZE 65536u
#define NPT_CONTEXT_STATUS_MAGIC     0x5354504eu
#define NPT_CONTEXT_STATUS_VERSION   2u
#define NPT_CONTEXT_STATUS_LOST_WORKER_EXIT 1u

/* MMIO doorbell: guest writes ring_id to its context slot; ids at or
 * beyond the host's mask width keep the RING_NOTIFY command path. */
#define NPT_DOORBELL_MAX_RINGS 128u

/* Single-producer / single-consumer token queue used for Win32 event
 * completion.  Each field lives on its own cache line and has exactly
 * one writer: the first 128 bytes are VMM-written, evt_tail and
 * evt_tokens are worker-written, evt_head and guest_waiters are
 * guest-written, and irq_pending is worker-set / VMM-exchanged. */
#define NPT_COMPLETION_QUEUE_SIZE 4096u /* power of two */

/* Reserved completion-queue tokens (never minted by npt_com_allocate_next_id):
 *   0          : queue-kick wake (npt_event_queue_kick)
 *   UINT64_MAX : host video-memory budget change notification */
#define NPT_EVENT_TOKEN_BUDGET_CHANGE 0xffffffffffffffffULL

struct npt_context_status_page {
   /* line 0 @0: existing header, VMM-written */
   uint32_t magic;
   uint32_t version;
   _Atomic uint32_t lost;
   uint32_t pad0;
   _Atomic uint64_t lost_ns;
   uint8_t pad1[128 - 24];

   /* line 1 @128: worker-written producer tail */
   _Atomic uint64_t evt_tail;
   uint8_t pad2[128 - 8];

   /* line 2 @256: guest-written consumer head + waiter count */
   _Atomic uint64_t evt_head;
   _Atomic uint32_t guest_waiters;
   uint8_t pad3[128 - 12];

   /* line 3 @384: worker stores 1, VMM exchanges to 0 */
   _Atomic uint32_t irq_pending;
   uint8_t pad4[128 - 4];

   uint8_t pad5[4096 - 512];

   /* @4096: worker-written token slots */
   _Atomic uint64_t evt_tokens[NPT_COMPLETION_QUEUE_SIZE];
};

_Static_assert(offsetof(struct npt_context_status_page, evt_tail) == 128,
               "evt_tail offset");
_Static_assert(offsetof(struct npt_context_status_page, evt_head) == 256,
               "evt_head offset");
_Static_assert(offsetof(struct npt_context_status_page, guest_waiters) == 264,
               "guest_waiters offset");
_Static_assert(offsetof(struct npt_context_status_page, irq_pending) == 384,
               "irq_pending offset");
_Static_assert(offsetof(struct npt_context_status_page, evt_tokens) == 4096,
               "evt_tokens offset");
_Static_assert(sizeof(struct npt_context_status_page) <=
                  NPT_CONTEXT_STATUS_PAGE_SIZE,
               "status page size");

struct npt_cmd_register_fence_feedback {
   struct npt_command_header header;
   /* header.object_id = guest fence id */
   uint32_t fb_res_id;
   uint32_t fb_offset;
   /* NPT_FENCE_FEEDBACK_API_* -- selects the GetCompletedValue vtable
    * the host poll calls. */
   uint32_t fence_api;
   uint32_t pad;
};

/* ====================================================================== */
/* DESC -- batched D3D12 descriptor writes                                */
/* ====================================================================== */

/* Replaces a run of single descriptor-write commands in a thread's
 * staged output.  The guest coalesces inside its per-thread stage, so
 * the batch occupies the same wire position -- and inherits the same
 * ordering -- as the individual commands it stands in for.  Async. */
#define NPT_TRANSPORT_DESC_BATCH 0u

#define NPT_DESC_BATCH_COPY_SIMPLE 1u  /* ID3D12Device::CopyDescriptorsSimple */
#define NPT_DESC_BATCH_CREATE_CBV  2u  /* ID3D12Device::CreateConstantBufferView */

/* In-place extension stops at this count, capping one wire command. */
#define NPT_DESC_BATCH_MAX_ENTRIES 256u

struct npt_desc_copy_entry {
   uint64_t dst;   /* D3D12_CPU_DESCRIPTOR_HANDLE.ptr */
   uint64_t src;   /* D3D12_CPU_DESCRIPTOR_HANDLE.ptr */
   uint32_t num;
   uint32_t _pad;
};

struct npt_desc_cbv_entry {
   uint64_t buffer_location; /* D3D12_CONSTANT_BUFFER_VIEW_DESC fields */
   uint32_t size_in_bytes;
   uint32_t has_desc;        /* 0 -> NULL desc on the host call */
   uint64_t dst;             /* D3D12_CPU_DESCRIPTOR_HANDLE.ptr */
};

struct npt_cmd_desc_batch {
   struct npt_command_header header;  /* cmd_size covers entries */
   uint64_t device_id;                /* ID3D12Device object id */
   uint32_t kind;                     /* NPT_DESC_BATCH_* */
   uint32_t heap_type;                /* COPY_SIMPLE only; 0 for CBV */
   uint32_t count;
   uint32_t _pad;
   /* followed by count entries */
};

_Static_assert(sizeof(struct npt_desc_copy_entry) == 24,
               "npt_desc_copy_entry size");
_Static_assert(sizeof(struct npt_desc_cbv_entry) == 24,
               "npt_desc_cbv_entry size");
_Static_assert(sizeof(struct npt_cmd_desc_batch) == 48,
               "npt_cmd_desc_batch size");

/* ====================================================================== */
/* NGX -- NGX super-resolution bridge                                     */
/* ====================================================================== */

/* Synchronous commands; every one expects a npt_cmd_ngx_reply.  The
 * header object_id is always a registered COM id (never a feature
 * token): IDXGIAdapter for QUERY_CAPS, the session ID3D12Device for
 * INIT/RELEASE/SHUTDOWN, ID3D12GraphicsCommandList for CREATE/EVAL;
 * D3D11 uses the corresponding device and device-context object ids.
 * Methods 2 and 3 are reserved for GET_SETTINGS and SCRATCH and are not
 * sent on this wire version. */
#define NPT_TRANSPORT_NGX_QUERY_CAPS 0u
#define NPT_TRANSPORT_NGX_INIT       1u
#define NPT_TRANSPORT_NGX_CREATE     4u
#define NPT_TRANSPORT_NGX_EVAL       5u
#define NPT_TRANSPORT_NGX_RELEASE    6u
#define NPT_TRANSPORT_NGX_SHUTDOWN   7u
#define NPT_TRANSPORT_NGX_CREATE_FG  8u
#define NPT_TRANSPORT_NGX_EVAL_FG    9u

#define NPT_TRANSPORT_NGX_D3D11_INIT       0x11u
#define NPT_TRANSPORT_NGX_D3D11_CREATE     0x14u
#define NPT_TRANSPORT_NGX_D3D11_EVAL       0x15u
#define NPT_TRANSPORT_NGX_D3D11_RELEASE    0x16u
#define NPT_TRANSPORT_NGX_D3D11_SHUTDOWN   0x17u

#define NPT_OP_NGX_QUERY_CAPS NPT_TRANSPORT_NGX_QUERY_CAPS
#define NPT_OP_NGX_INIT NPT_TRANSPORT_NGX_INIT
#define NPT_OP_NGX_CREATE NPT_TRANSPORT_NGX_CREATE
#define NPT_OP_NGX_EVAL NPT_TRANSPORT_NGX_EVAL
#define NPT_OP_NGX_RELEASE NPT_TRANSPORT_NGX_RELEASE
#define NPT_OP_NGX_SHUTDOWN NPT_TRANSPORT_NGX_SHUTDOWN
#define NPT_OP_NGX_CREATE_FG NPT_TRANSPORT_NGX_CREATE_FG
#define NPT_OP_NGX_EVAL_FG NPT_TRANSPORT_NGX_EVAL_FG
#define NPT_OP_NGX_D3D11_INIT NPT_TRANSPORT_NGX_D3D11_INIT
#define NPT_OP_NGX_D3D11_CREATE NPT_TRANSPORT_NGX_D3D11_CREATE
#define NPT_OP_NGX_D3D11_EVAL NPT_TRANSPORT_NGX_D3D11_EVAL
#define NPT_OP_NGX_D3D11_RELEASE NPT_TRANSPORT_NGX_D3D11_RELEASE
#define NPT_OP_NGX_D3D11_SHUTDOWN NPT_TRANSPORT_NGX_D3D11_SHUTDOWN

#define NPT_NGX_CAP_SUPER_SAMPLING_D3D12 (1u << 0)
#define NPT_NGX_CAP_SUPER_SAMPLING NPT_NGX_CAP_SUPER_SAMPLING_D3D12
#define NPT_NGX_CAP_SUPER_SAMPLING_D3D11 (1u << 1)
#define NPT_NGX_CAP_EXTENDED_QUALITY (1u << 2)
#define NPT_NGX_CAP_FRAME_GENERATION_D3D12 (1u << 3)

#define NPT_NGX_QUALITY_MAX_PERF          0
#define NPT_NGX_QUALITY_BALANCED          1
#define NPT_NGX_QUALITY_MAX_QUALITY       2
#define NPT_NGX_QUALITY_ULTRA_PERFORMANCE  3
#define NPT_NGX_QUALITY_ULTRA_QUALITY     4
#define NPT_NGX_QUALITY_DLAA              5
#define NPT_NGX_QUALITY_MAX NPT_NGX_QUALITY_DLAA

static inline bool
npt_ngx_op_is_d3d11(uint32_t method)
{
   switch (method) {
   case NPT_TRANSPORT_NGX_D3D11_INIT:
   case NPT_TRANSPORT_NGX_D3D11_CREATE:
   case NPT_TRANSPORT_NGX_D3D11_EVAL:
   case NPT_TRANSPORT_NGX_D3D11_RELEASE:
   case NPT_TRANSPORT_NGX_D3D11_SHUTDOWN:
      return true;
   default:
      return false;
   }
}

/* npt_cmd_ngx_reply.header.cmd_return values: the NVSDK_NGX_Result code
 * (success is 1, not S_OK).  FAIL also maps transport-level errors;
 * NOT_SUPPORTED covers a missing host entry point or a flag outside the
 * whitelist; INVALID_PARAMETER is local validation failure. */
#define NPT_NGX_RESULT_SUCCESS            1u
#define NPT_NGX_RESULT_FAIL               0xBAD00000u
#define NPT_NGX_RESULT_NOT_SUPPORTED      0xBAD00001u
#define NPT_NGX_RESULT_INVALID_PARAMETER  0xBAD00005u

#define NPT_NGX_FEATURE_SR 1u
#define NPT_NGX_FEATURE_FG 11u

#define NPT_NGX_FG_HAS_OUTPUT_REAL      (1u << 0)
#define NPT_NGX_FG_HAS_HUDLESS          (1u << 1)
#define NPT_NGX_FG_HAS_BIDIR_DISTORTION (1u << 2)
#define NPT_NGX_FG_HAS_CAMERA_MATRIX    (1u << 3)
#define NPT_NGX_FG_HAS_CAMERA_VECTORS   (1u << 4)
#define NPT_NGX_FG_HAS_BIDIR_SCALARS    (1u << 5)
#define NPT_NGX_FG_HAS_UI_SUBRECT       (1u << 6)
#define NPT_NGX_FG_PRESENT_FLAGS_MASK   0x7fu

/* CREATE flags are the 8 NGX DLSS create-flag bits, forwarded verbatim
 * to the backend (which is authoritative for their meanings); bits
 * above 0xff are rejected as NOT_SUPPORTED.  The named bits are the
 * ones the host itself inspects. */
#define NPT_NGX_CREATE_FLAG_MV_LOW_RES     0x02u
#define NPT_NGX_CREATE_FLAG_DEPTH_INVERTED 0x08u
#define NPT_NGX_CREATE_FLAG_AUTO_EXPOSURE  0x40u
#define NPT_NGX_CREATE_FLAGS_MASK          0xffu

#define NPT_NGX_MIN_DIM 1u
#define NPT_NGX_MAX_DIM 16384u
#define NPT_NGX_MAX_LIVE_FEATURES 64u

struct npt_cmd_ngx_query_caps {
   struct npt_command_header header;
};

struct npt_cmd_ngx_init {
   struct npt_command_header header;
   uint64_t application_id;
   uint32_t sdk_version;
   uint32_t pad;
};

struct npt_cmd_ngx_create {
   struct npt_command_header header;
   uint64_t device_id;      /* session device object id */
   uint32_t feature_id;     /* NPT_NGX_FEATURE_SR */
   uint32_t in_w;
   uint32_t in_h;
   uint32_t out_w;
   uint32_t out_h;
   int32_t  quality;        /* NPT_NGX_QUALITY_* */
   uint32_t create_flags;   /* NPT_NGX_CREATE_FLAG_* */
   uint32_t pad;
};

struct npt_cmd_ngx_eval {
   struct npt_command_header header;
   uint64_t token;          /* feature token from CREATE's reply */
   uint64_t color;          /* COM object ids; exposure 0 = absent */
   uint64_t output;
   uint64_t depth;
   uint64_t motion;
   uint64_t exposure;
   uint32_t render_w;       /* 0 < render_w <= CREATE in_w <= out_w */
   uint32_t render_h;       /* 0 < render_h <= CREATE in_h <= out_h */
   float    jitter_x;
   float    jitter_y;
   float    mv_scale_x;
   float    mv_scale_y;
   float    pre_exposure;
   uint32_t reset;          /* 0 or 1 */
};

/* Frame generation shares RELEASE and SHUTDOWN with super-resolution. */
struct npt_ngx_subrect {
   uint32_t base_x, base_y, width, height;
};

struct npt_cmd_ngx_create_fg {
   struct npt_command_header header; /* object_id: D3D12 command list */
   uint64_t device_id;               /* session D3D12 device */
   uint32_t width, height;
   uint32_t backbuffer_format;       /* DXGI_FORMAT, 0 = unset */
   uint32_t create_flags;
};

struct npt_cmd_ngx_eval_fg {
   struct npt_command_header header; /* object_id: D3D12 command list */
   uint64_t token;
   uint64_t backbuffer, mvecs, depth, output_interpolated;
   uint64_t output_real, hudless, bidir_distortion; /* 0 = null */
   uint32_t present_flags;
   int32_t reset, depth_inverted, run_lowres_mvec_pass, bidir_is_low_precision;
   uint32_t eval_flags, ui_subrect_w, ui_subrect_h;
   struct npt_ngx_subrect backbuffer_subrect, depth_subrect, mvecs_subrect;
   struct npt_ngx_subrect bidir_subrect, hudless_subrect;
   float camera_near, camera_far, camera_fov, camera_aspect;
   float mvec_scale_x, mvec_scale_y, jitter_x, jitter_y, bidir_bias, bidir_scale;
   float camera_right[3], camera_up[3], camera_fwd[3], camera_pos[3];
   float camera_view_to_clip[16];
};

struct npt_cmd_ngx_release {
   struct npt_command_header header;
   uint64_t token;
};

struct npt_cmd_ngx_shutdown {
   struct npt_command_header header;
};

/* Unified 16-byte reply: cmd_type echoes the request, cmd_return is an
 * NPT_NGX_RESULT_* code, value is the CREATE feature token on success
 * (or the QUERY_CAPS bit set) and 0 on any failure. */
struct npt_cmd_ngx_reply {
   struct npt_reply_header header;
   uint64_t value;
};

_Static_assert(sizeof(struct npt_cmd_ngx_query_caps) == 24,
               "npt_cmd_ngx_query_caps size");
_Static_assert(sizeof(struct npt_cmd_ngx_init) == 40,
               "npt_cmd_ngx_init size");
_Static_assert(offsetof(struct npt_cmd_ngx_init, application_id) == 24,
               "application_id offset");
_Static_assert(offsetof(struct npt_cmd_ngx_init, sdk_version) == 32,
               "sdk_version offset");
_Static_assert(sizeof(struct npt_cmd_ngx_create) == 64,
               "npt_cmd_ngx_create size");
_Static_assert(offsetof(struct npt_cmd_ngx_create, device_id) == 24,
               "device_id offset");
_Static_assert(offsetof(struct npt_cmd_ngx_create, feature_id) == 32,
               "feature_id offset");
_Static_assert(offsetof(struct npt_cmd_ngx_create, quality) == 52,
               "quality offset");
_Static_assert(offsetof(struct npt_cmd_ngx_create, create_flags) == 56,
               "create_flags offset");
_Static_assert(sizeof(struct npt_cmd_ngx_eval) == 104,
               "npt_cmd_ngx_eval size");
_Static_assert(offsetof(struct npt_cmd_ngx_eval, token) == 24,
               "token offset");
_Static_assert(offsetof(struct npt_cmd_ngx_eval, color) == 32,
               "color offset");
_Static_assert(offsetof(struct npt_cmd_ngx_eval, exposure) == 64,
               "exposure offset");
_Static_assert(offsetof(struct npt_cmd_ngx_eval, render_w) == 72,
               "render_w offset");
_Static_assert(offsetof(struct npt_cmd_ngx_eval, jitter_x) == 80,
               "jitter_x offset");
_Static_assert(offsetof(struct npt_cmd_ngx_eval, pre_exposure) == 96,
               "pre_exposure offset");
_Static_assert(offsetof(struct npt_cmd_ngx_eval, reset) == 100,
               "reset offset");
_Static_assert(sizeof(struct npt_cmd_ngx_release) == 32,
               "npt_cmd_ngx_release size");
_Static_assert(sizeof(struct npt_cmd_ngx_shutdown) == 24,
               "npt_cmd_ngx_shutdown size");
_Static_assert(sizeof(struct npt_cmd_ngx_reply) == 16,
               "npt_cmd_ngx_reply size");
_Static_assert(offsetof(struct npt_cmd_ngx_reply, value) == 8,
               "reply value offset");

_Static_assert(sizeof(struct npt_ngx_subrect) == 16, "ngx subrect size");
_Static_assert(sizeof(struct npt_cmd_ngx_create_fg) == 48, "ngx create fg size");
_Static_assert(offsetof(struct npt_cmd_ngx_create_fg, device_id) == 24, "fg device_id offset");
_Static_assert(offsetof(struct npt_cmd_ngx_create_fg, width) == 32, "fg width offset");
_Static_assert(offsetof(struct npt_cmd_ngx_create_fg, height) == 36, "fg height offset");
_Static_assert(offsetof(struct npt_cmd_ngx_create_fg, backbuffer_format) == 40, "fg backbuffer_format offset");
_Static_assert(offsetof(struct npt_cmd_ngx_create_fg, create_flags) == 44, "fg create_flags offset");
_Static_assert(sizeof(struct npt_cmd_ngx_eval_fg) == 352, "ngx eval fg size");
_Static_assert(offsetof(struct npt_cmd_ngx_eval_fg, token) == 24, "fg token offset");
_Static_assert(offsetof(struct npt_cmd_ngx_eval_fg, backbuffer) == 32, "fg backbuffer offset");
_Static_assert(offsetof(struct npt_cmd_ngx_eval_fg, mvecs) == 40, "fg mvecs offset");
_Static_assert(offsetof(struct npt_cmd_ngx_eval_fg, depth) == 48, "fg depth offset");
_Static_assert(offsetof(struct npt_cmd_ngx_eval_fg, output_interpolated) == 56, "fg output_interpolated offset");
_Static_assert(offsetof(struct npt_cmd_ngx_eval_fg, output_real) == 64, "fg output_real offset");
_Static_assert(offsetof(struct npt_cmd_ngx_eval_fg, hudless) == 72, "fg hudless offset");
_Static_assert(offsetof(struct npt_cmd_ngx_eval_fg, bidir_distortion) == 80, "fg bidir_distortion offset");
_Static_assert(offsetof(struct npt_cmd_ngx_eval_fg, present_flags) == 88, "fg present_flags offset");
_Static_assert(offsetof(struct npt_cmd_ngx_eval_fg, reset) == 92, "fg reset offset");
_Static_assert(offsetof(struct npt_cmd_ngx_eval_fg, depth_inverted) == 96, "fg depth_inverted offset");
_Static_assert(offsetof(struct npt_cmd_ngx_eval_fg, run_lowres_mvec_pass) == 100, "fg run_lowres_mvec_pass offset");
_Static_assert(offsetof(struct npt_cmd_ngx_eval_fg, bidir_is_low_precision) == 104, "fg bidir_is_low_precision offset");
_Static_assert(offsetof(struct npt_cmd_ngx_eval_fg, eval_flags) == 108, "fg eval_flags offset");
_Static_assert(offsetof(struct npt_cmd_ngx_eval_fg, ui_subrect_w) == 112, "fg ui_subrect_w offset");
_Static_assert(offsetof(struct npt_cmd_ngx_eval_fg, ui_subrect_h) == 116, "fg ui_subrect_h offset");
_Static_assert(offsetof(struct npt_cmd_ngx_eval_fg, backbuffer_subrect) == 120, "fg backbuffer_subrect offset");
_Static_assert(offsetof(struct npt_cmd_ngx_eval_fg, depth_subrect) == 136, "fg depth_subrect offset");
_Static_assert(offsetof(struct npt_cmd_ngx_eval_fg, mvecs_subrect) == 152, "fg mvecs_subrect offset");
_Static_assert(offsetof(struct npt_cmd_ngx_eval_fg, bidir_subrect) == 168, "fg bidir_subrect offset");
_Static_assert(offsetof(struct npt_cmd_ngx_eval_fg, hudless_subrect) == 184, "fg hudless_subrect offset");
_Static_assert(offsetof(struct npt_cmd_ngx_eval_fg, camera_near) == 200, "fg camera_near offset");
_Static_assert(offsetof(struct npt_cmd_ngx_eval_fg, camera_far) == 204, "fg camera_far offset");
_Static_assert(offsetof(struct npt_cmd_ngx_eval_fg, camera_fov) == 208, "fg camera_fov offset");
_Static_assert(offsetof(struct npt_cmd_ngx_eval_fg, camera_aspect) == 212, "fg camera_aspect offset");
_Static_assert(offsetof(struct npt_cmd_ngx_eval_fg, mvec_scale_x) == 216, "fg mvec_scale_x offset");
_Static_assert(offsetof(struct npt_cmd_ngx_eval_fg, mvec_scale_y) == 220, "fg mvec_scale_y offset");
_Static_assert(offsetof(struct npt_cmd_ngx_eval_fg, jitter_x) == 224, "fg jitter_x offset");
_Static_assert(offsetof(struct npt_cmd_ngx_eval_fg, jitter_y) == 228, "fg jitter_y offset");
_Static_assert(offsetof(struct npt_cmd_ngx_eval_fg, bidir_bias) == 232, "fg bidir_bias offset");
_Static_assert(offsetof(struct npt_cmd_ngx_eval_fg, bidir_scale) == 236, "fg bidir_scale offset");
_Static_assert(offsetof(struct npt_cmd_ngx_eval_fg, camera_right) == 240, "fg camera_right offset");
_Static_assert(offsetof(struct npt_cmd_ngx_eval_fg, camera_up) == 252, "fg camera_up offset");
_Static_assert(offsetof(struct npt_cmd_ngx_eval_fg, camera_fwd) == 264, "fg camera_fwd offset");
_Static_assert(offsetof(struct npt_cmd_ngx_eval_fg, camera_pos) == 276, "fg camera_pos offset");
_Static_assert(offsetof(struct npt_cmd_ngx_eval_fg, camera_view_to_clip) == 288, "fg camera_view_to_clip offset");

/* Guest-side encoders. */

static inline void
npt_ngx_init_header(struct npt_command_header *hdr, uint32_t method,
                    uint64_t object_id, uint32_t size)
{
   hdr->cmd_type =
      NPT_TRANSPORT_CMD_TYPE(NPT_TRANSPORT_SUBGROUP_NGX, method);
   hdr->cmd_flags = NPT_CMD_FLAG_REPLY;
   hdr->object_id = object_id;
   hdr->cmd_size = size;
   hdr->reserved = 0;
}

static inline void
npt_ngx_encode_query_caps(struct npt_cmd_ngx_query_caps *c,
                          uint64_t adapter_id)
{
   npt_ngx_init_header(&c->header, NPT_TRANSPORT_NGX_QUERY_CAPS,
                       adapter_id, sizeof(*c));
}

static inline void
npt_ngx_encode_init(struct npt_cmd_ngx_init *c, uint64_t device_id,
                    uint64_t application_id, uint32_t sdk_version)
{
   npt_ngx_init_header(&c->header, NPT_TRANSPORT_NGX_INIT,
                       device_id, sizeof(*c));
   c->application_id = application_id;
   c->sdk_version = sdk_version;
   c->pad = 0;
}

static inline void
npt_ngx_encode_create(struct npt_cmd_ngx_create *c, uint64_t list_id,
                      uint64_t device_id, uint32_t in_w, uint32_t in_h,
                      uint32_t out_w, uint32_t out_h, int32_t quality,
                      uint32_t create_flags)
{
   npt_ngx_init_header(&c->header, NPT_TRANSPORT_NGX_CREATE,
                       list_id, sizeof(*c));
   c->device_id = device_id;
   c->feature_id = NPT_NGX_FEATURE_SR;
   c->in_w = in_w;
   c->in_h = in_h;
   c->out_w = out_w;
   c->out_h = out_h;
   c->quality = quality;
   c->create_flags = create_flags;
   c->pad = 0;
}

static inline void
npt_ngx_encode_eval(struct npt_cmd_ngx_eval *c, uint64_t list_id,
                    uint64_t token, uint64_t color, uint64_t output,
                    uint64_t depth, uint64_t motion, uint64_t exposure,
                    uint32_t render_w, uint32_t render_h,
                    float jitter_x, float jitter_y,
                    float mv_scale_x, float mv_scale_y,
                    float pre_exposure, uint32_t reset)
{
   npt_ngx_init_header(&c->header, NPT_TRANSPORT_NGX_EVAL,
                       list_id, sizeof(*c));
   c->token = token;
   c->color = color;
   c->output = output;
   c->depth = depth;
   c->motion = motion;
   c->exposure = exposure;
   c->render_w = render_w;
   c->render_h = render_h;
   c->jitter_x = jitter_x;
   c->jitter_y = jitter_y;
   c->mv_scale_x = mv_scale_x;
   c->mv_scale_y = mv_scale_y;
   c->pre_exposure = pre_exposure;
   c->reset = reset;
}

/* Value objects may be encoded in place.  All fields, including absent
 * optional values, are copied verbatim; presence is carried separately. */
static inline void
npt_ngx_encode_create_fg(struct npt_cmd_ngx_create_fg *c, uint64_t list_id,
                         uint64_t device_id, uint32_t width, uint32_t height,
                         uint32_t backbuffer_format, uint32_t create_flags)
{
   npt_ngx_init_header(&c->header, NPT_TRANSPORT_NGX_CREATE_FG,
                       list_id, sizeof(*c));
   c->device_id = device_id;
   c->width = width;
   c->height = height;
   c->backbuffer_format = backbuffer_format;
   c->create_flags = create_flags;
}

static inline void
npt_ngx_encode_eval_fg(struct npt_cmd_ngx_eval_fg *c, uint64_t list_id,
                       const struct npt_cmd_ngx_eval_fg *value)
{
   *c = *value;
   npt_ngx_init_header(&c->header, NPT_TRANSPORT_NGX_EVAL_FG,
                       list_id, sizeof(*c));
}

static inline void
npt_ngx_encode_release(struct npt_cmd_ngx_release *c, uint64_t device_id,
                       uint64_t token)
{
   npt_ngx_init_header(&c->header, NPT_TRANSPORT_NGX_RELEASE,
                       device_id, sizeof(*c));
   c->token = token;
}

static inline void
npt_ngx_encode_shutdown(struct npt_cmd_ngx_shutdown *c, uint64_t device_id)
{
   npt_ngx_init_header(&c->header, NPT_TRANSPORT_NGX_SHUTDOWN,
                       device_id, sizeof(*c));
}

static inline void
npt_ngx_encode_d3d11_init(struct npt_cmd_ngx_init *c, uint64_t device_id,
                    uint64_t application_id, uint32_t sdk_version)
{
   npt_ngx_init_header(&c->header, NPT_TRANSPORT_NGX_D3D11_INIT,
                       device_id, sizeof(*c));
   c->application_id = application_id;
   c->sdk_version = sdk_version;
   c->pad = 0;
}

static inline void
npt_ngx_encode_d3d11_create(struct npt_cmd_ngx_create *c, uint64_t list_id,
                      uint64_t device_id, uint32_t in_w, uint32_t in_h,
                      uint32_t out_w, uint32_t out_h, int32_t quality,
                      uint32_t create_flags)
{
   npt_ngx_init_header(&c->header, NPT_TRANSPORT_NGX_D3D11_CREATE,
                       list_id, sizeof(*c));
   c->device_id = device_id;
   c->feature_id = NPT_NGX_FEATURE_SR;
   c->in_w = in_w;
   c->in_h = in_h;
   c->out_w = out_w;
   c->out_h = out_h;
   c->quality = quality;
   c->create_flags = create_flags;
   c->pad = 0;
}

static inline void
npt_ngx_encode_d3d11_eval(struct npt_cmd_ngx_eval *c, uint64_t list_id,
                    uint64_t token, uint64_t color, uint64_t output,
                    uint64_t depth, uint64_t motion, uint64_t exposure,
                    uint32_t render_w, uint32_t render_h,
                    float jitter_x, float jitter_y,
                    float mv_scale_x, float mv_scale_y,
                    float pre_exposure, uint32_t reset)
{
   npt_ngx_init_header(&c->header, NPT_TRANSPORT_NGX_D3D11_EVAL,
                       list_id, sizeof(*c));
   c->token = token;
   c->color = color;
   c->output = output;
   c->depth = depth;
   c->motion = motion;
   c->exposure = exposure;
   c->render_w = render_w;
   c->render_h = render_h;
   c->jitter_x = jitter_x;
   c->jitter_y = jitter_y;
   c->mv_scale_x = mv_scale_x;
   c->mv_scale_y = mv_scale_y;
   c->pre_exposure = pre_exposure;
   c->reset = reset;
}

static inline void
npt_ngx_encode_d3d11_release(struct npt_cmd_ngx_release *c, uint64_t device_id,
                       uint64_t token)
{
   npt_ngx_init_header(&c->header, NPT_TRANSPORT_NGX_D3D11_RELEASE,
                       device_id, sizeof(*c));
   c->token = token;
}

static inline void
npt_ngx_encode_d3d11_shutdown(struct npt_cmd_ngx_shutdown *c, uint64_t device_id)
{
   npt_ngx_init_header(&c->header, NPT_TRANSPORT_NGX_D3D11_SHUTDOWN,
                       device_id, sizeof(*c));
}

/* Host-side decoders.  A false return means the bytes are malformed --
 * wrong size, routing fields, reserved word or pad, a zero owner
 * object_id, or flags other than exactly REPLY -- which the host treats
 * as a fatal stream error, not a reply. */

static inline bool
npt_ngx_decode_copy(const void *src, uint32_t size, void *dst,
                    uint32_t expected, uint32_t method)
{
   struct npt_command_header hdr;

   if (!src || size != expected)
      return false;
   memcpy(&hdr, src, sizeof(hdr));
   if (hdr.cmd_type !=
          NPT_TRANSPORT_CMD_TYPE(NPT_TRANSPORT_SUBGROUP_NGX, method) ||
       hdr.cmd_size != expected || hdr.reserved != 0 ||
       hdr.cmd_flags != NPT_CMD_FLAG_REPLY || hdr.object_id == 0)
      return false;
   memcpy(dst, src, expected);
   return true;
}

static inline bool
npt_ngx_decode_query_caps(const void *src, uint32_t size,
                          struct npt_cmd_ngx_query_caps *dst)
{
   return npt_ngx_decode_copy(src, size, dst, sizeof(*dst),
                              NPT_TRANSPORT_NGX_QUERY_CAPS);
}

static inline bool
npt_ngx_decode_init(const void *src, uint32_t size,
                    struct npt_cmd_ngx_init *dst)
{
   return npt_ngx_decode_copy(src, size, dst, sizeof(*dst),
                              NPT_TRANSPORT_NGX_INIT) &&
          dst->pad == 0;
}

static inline bool
npt_ngx_decode_create(const void *src, uint32_t size,
                      struct npt_cmd_ngx_create *dst)
{
   return npt_ngx_decode_copy(src, size, dst, sizeof(*dst),
                              NPT_TRANSPORT_NGX_CREATE) &&
          dst->pad == 0;
}

static inline bool
npt_ngx_decode_eval(const void *src, uint32_t size,
                    struct npt_cmd_ngx_eval *dst)
{
   return npt_ngx_decode_copy(src, size, dst, sizeof(*dst),
                              NPT_TRANSPORT_NGX_EVAL);
}

static inline bool
npt_ngx_decode_create_fg(const void *src, uint32_t size,
                         struct npt_cmd_ngx_create_fg *dst)
{
   return npt_ngx_decode_copy(src, size, dst, sizeof(*dst),
                              NPT_TRANSPORT_NGX_CREATE_FG);
}

static inline bool
npt_ngx_decode_eval_fg(const void *src, uint32_t size,
                       struct npt_cmd_ngx_eval_fg *dst)
{
   return npt_ngx_decode_copy(src, size, dst, sizeof(*dst),
                              NPT_TRANSPORT_NGX_EVAL_FG);
}

static inline bool
npt_ngx_decode_release(const void *src, uint32_t size,
                       struct npt_cmd_ngx_release *dst)
{
   return npt_ngx_decode_copy(src, size, dst, sizeof(*dst),
                              NPT_TRANSPORT_NGX_RELEASE);
}

static inline bool
npt_ngx_decode_shutdown(const void *src, uint32_t size,
                        struct npt_cmd_ngx_shutdown *dst)
{
   return npt_ngx_decode_copy(src, size, dst, sizeof(*dst),
                              NPT_TRANSPORT_NGX_SHUTDOWN);
}

static inline bool
npt_ngx_decode_d3d11_init(const void *src, uint32_t size,
                    struct npt_cmd_ngx_init *dst)
{
   return npt_ngx_decode_copy(src, size, dst, sizeof(*dst),
                              NPT_TRANSPORT_NGX_D3D11_INIT) &&
          dst->pad == 0;
}

static inline bool
npt_ngx_decode_d3d11_create(const void *src, uint32_t size,
                      struct npt_cmd_ngx_create *dst)
{
   return npt_ngx_decode_copy(src, size, dst, sizeof(*dst),
                              NPT_TRANSPORT_NGX_D3D11_CREATE) &&
          dst->pad == 0;
}

static inline bool
npt_ngx_decode_d3d11_eval(const void *src, uint32_t size,
                    struct npt_cmd_ngx_eval *dst)
{
   return npt_ngx_decode_copy(src, size, dst, sizeof(*dst),
                              NPT_TRANSPORT_NGX_D3D11_EVAL);
}

static inline bool
npt_ngx_decode_d3d11_release(const void *src, uint32_t size,
                       struct npt_cmd_ngx_release *dst)
{
   return npt_ngx_decode_copy(src, size, dst, sizeof(*dst),
                              NPT_TRANSPORT_NGX_D3D11_RELEASE);
}

static inline bool
npt_ngx_decode_d3d11_shutdown(const void *src, uint32_t size,
                        struct npt_cmd_ngx_shutdown *dst)
{
   return npt_ngx_decode_copy(src, size, dst, sizeof(*dst),
                              NPT_TRANSPORT_NGX_D3D11_SHUTDOWN);
}


/* Value validators, shared by both ends.  These run after a successful
 * decode; a false return is a normal NPT_NGX_RESULT_INVALID_PARAMETER /
 * NOT_SUPPORTED failure, not a stream error. */

static inline bool
npt_ngx_valid_dim(uint32_t d)
{
   return d >= NPT_NGX_MIN_DIM && d <= NPT_NGX_MAX_DIM;
}

static inline bool
npt_ngx_valid_create(const struct npt_cmd_ngx_create *c)
{
   return c->device_id != 0 &&
      c->feature_id == NPT_NGX_FEATURE_SR &&
      npt_ngx_valid_dim(c->in_w) && npt_ngx_valid_dim(c->in_h) &&
      npt_ngx_valid_dim(c->out_w) && npt_ngx_valid_dim(c->out_h) &&
      c->in_w <= c->out_w && c->in_h <= c->out_h &&
      c->quality >= 0 && c->quality <= NPT_NGX_QUALITY_MAX &&
      (c->create_flags & ~NPT_NGX_CREATE_FLAGS_MASK) == 0;
}

static inline bool
npt_ngx_valid_eval(const struct npt_cmd_ngx_eval *c)
{
   /* The host additionally checks render_w/h <= the feature's recorded
    * CREATE input dimensions and token against its live table.  CREATE
    * input and output may be equal (e.g. DLAA). */
   return c->token != 0 &&
      c->color != 0 && c->output != 0 && c->depth != 0 && c->motion != 0 &&
      npt_ngx_valid_dim(c->render_w) && npt_ngx_valid_dim(c->render_h) &&
      (c->reset == 0 || c->reset == 1) &&
      isfinite(c->jitter_x) && isfinite(c->jitter_y) &&
      isfinite(c->mv_scale_x) && isfinite(c->mv_scale_y) &&
      isfinite(c->pre_exposure);
}

static inline bool
npt_ngx_validate_create_fg(const struct npt_cmd_ngx_create_fg *c)
{
   return c->device_id != 0 && npt_ngx_valid_dim(c->width) &&
      npt_ngx_valid_dim(c->height);
}

static inline bool
npt_ngx_validate_eval_fg(const struct npt_cmd_ngx_eval_fg *c)
{
   if (!c->token || !c->backbuffer || !c->mvecs || !c->depth ||
       !c->output_interpolated ||
       (c->present_flags & ~NPT_NGX_FG_PRESENT_FLAGS_MASK) ||
       (c->reset != 0 && c->reset != 1) ||
       (c->depth_inverted != 0 && c->depth_inverted != 1) ||
       (c->run_lowres_mvec_pass != 0 && c->run_lowres_mvec_pass != 1) ||
       (c->bidir_is_low_precision != 0 && c->bidir_is_low_precision != 1) ||
       !isfinite(c->camera_near) || !isfinite(c->camera_far) ||
       !isfinite(c->camera_fov) || !isfinite(c->camera_aspect) ||
       !isfinite(c->mvec_scale_x) || !isfinite(c->mvec_scale_y) ||
       !isfinite(c->jitter_x) || !isfinite(c->jitter_y) ||
       !isfinite(c->bidir_bias) || !isfinite(c->bidir_scale))
      return false;
   for (unsigned i = 0; i < 3; i++) {
      if (!isfinite(c->camera_right[i]) || !isfinite(c->camera_up[i]) ||
          !isfinite(c->camera_fwd[i]) || !isfinite(c->camera_pos[i]))
         return false;
   }
   for (unsigned i = 0; i < 16; i++) {
      if (!isfinite(c->camera_view_to_clip[i]))
         return false;
   }
   return true;
}

/* Reply encode/decode.  value is forced to 0 unless the result is
 * NPT_NGX_RESULT_SUCCESS. */

static inline void
npt_ngx_encode_reply(struct npt_cmd_ngx_reply *r, uint32_t cmd_type,
                     uint32_t result, uint64_t value)
{
   r->header.cmd_type = cmd_type;
   r->header.cmd_return = result;
   r->value = (result == NPT_NGX_RESULT_SUCCESS) ? value : 0;
}

static inline bool
npt_ngx_decode_reply(const void *src, uint32_t size, uint32_t cmd_type,
                     struct npt_cmd_ngx_reply *dst)
{
   const struct npt_cmd_ngx_reply *r = src;

   if (!src || size != sizeof(*dst) || r->header.cmd_type != cmd_type)
      return false;
   memcpy(dst, src, sizeof(*dst));
   return true;
}

#endif /* NPT_PROTOCOL_TRANSPORT_H */
