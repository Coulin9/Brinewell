/* Copyright 2026 Turing Software LLC
 * SPDX-License-Identifier: MIT
 */
#ifndef NPT_D3D12_DXR_H
#define NPT_D3D12_DXR_H

#include "npt_cs.h"

static inline D3D12_RAYTRACING_TIER
npt_d3d12_raytracing_tier(uint32_t caps, D3D12_RAYTRACING_TIER tier)
{
   if (!(caps & NPT_CAPS_RAYTRACING))
      return D3D12_RAYTRACING_TIER_NOT_SUPPORTED;
   return tier > D3D12_RAYTRACING_TIER_1_1 ? D3D12_RAYTRACING_TIER_1_1 : tier;
}

/* Compare pointers for equality only: unrelated pointers cannot be ordered or
 * subtracted in C.  Never send an unresolved association to the codec. */
static inline bool
npt_d3d12_validate_state_object_desc(const D3D12_STATE_OBJECT_DESC *desc)
{
   if (!desc || (desc->NumSubobjects && !desc->pSubobjects))
      return false;
   for (UINT i = 0; i < desc->NumSubobjects; i++) {
      const D3D12_STATE_SUBOBJECT *sub = &desc->pSubobjects[i];
      if (!sub->pDesc)
         return false;
      /* Keep this list in sync with the state-object wire decoder. */
      switch (sub->Type) {
      case D3D12_STATE_SUBOBJECT_TYPE_STATE_OBJECT_CONFIG:
      case D3D12_STATE_SUBOBJECT_TYPE_GLOBAL_ROOT_SIGNATURE:
      case D3D12_STATE_SUBOBJECT_TYPE_LOCAL_ROOT_SIGNATURE:
      case D3D12_STATE_SUBOBJECT_TYPE_NODE_MASK:
      case D3D12_STATE_SUBOBJECT_TYPE_DXIL_LIBRARY:
      case D3D12_STATE_SUBOBJECT_TYPE_EXISTING_COLLECTION:
      case D3D12_STATE_SUBOBJECT_TYPE_SUBOBJECT_TO_EXPORTS_ASSOCIATION:
      case D3D12_STATE_SUBOBJECT_TYPE_DXIL_SUBOBJECT_TO_EXPORTS_ASSOCIATION:
      case D3D12_STATE_SUBOBJECT_TYPE_RAYTRACING_SHADER_CONFIG:
      case D3D12_STATE_SUBOBJECT_TYPE_RAYTRACING_PIPELINE_CONFIG:
      case D3D12_STATE_SUBOBJECT_TYPE_HIT_GROUP:
      case D3D12_STATE_SUBOBJECT_TYPE_RAYTRACING_PIPELINE_CONFIG1:
      case D3D12_STATE_SUBOBJECT_TYPE_WORK_GRAPH:
      case D3D12_STATE_SUBOBJECT_TYPE_STREAM_OUTPUT:
      case D3D12_STATE_SUBOBJECT_TYPE_BLEND:
      case D3D12_STATE_SUBOBJECT_TYPE_SAMPLE_MASK:
      case D3D12_STATE_SUBOBJECT_TYPE_RASTERIZER:
      case D3D12_STATE_SUBOBJECT_TYPE_DEPTH_STENCIL:
      case D3D12_STATE_SUBOBJECT_TYPE_INPUT_LAYOUT:
      case D3D12_STATE_SUBOBJECT_TYPE_IB_STRIP_CUT_VALUE:
      case D3D12_STATE_SUBOBJECT_TYPE_PRIMITIVE_TOPOLOGY:
      case D3D12_STATE_SUBOBJECT_TYPE_RENDER_TARGET_FORMATS:
      case D3D12_STATE_SUBOBJECT_TYPE_DEPTH_STENCIL_FORMAT:
      case D3D12_STATE_SUBOBJECT_TYPE_SAMPLE_DESC:
      case D3D12_STATE_SUBOBJECT_TYPE_FLAGS:
      case D3D12_STATE_SUBOBJECT_TYPE_DEPTH_STENCIL1:
      case D3D12_STATE_SUBOBJECT_TYPE_VIEW_INSTANCING:
      case D3D12_STATE_SUBOBJECT_TYPE_DEPTH_STENCIL2:
      case D3D12_STATE_SUBOBJECT_TYPE_GENERIC_PROGRAM:
         break;
      default:
         return false;
      }
      if (sub->Type == D3D12_STATE_SUBOBJECT_TYPE_DXIL_LIBRARY) {
         const D3D12_DXIL_LIBRARY_DESC *lib = sub->pDesc;
         if ((lib->NumExports && !lib->pExports) ||
             (lib->DXILLibrary.BytecodeLength && !lib->DXILLibrary.pShaderBytecode) ||
             lib->DXILLibrary.BytecodeLength > (256u << 20))
            return false;
      } else if (sub->Type == D3D12_STATE_SUBOBJECT_TYPE_WORK_GRAPH) {
         const D3D12_WORK_GRAPH_DESC *graph = sub->pDesc;
         if ((graph->NumEntrypoints && !graph->pEntrypoints) ||
             (graph->NumExplicitlyDefinedNodes && !graph->pExplicitlyDefinedNodes))
            return false;
      } else if (sub->Type == D3D12_STATE_SUBOBJECT_TYPE_EXISTING_COLLECTION) {
         const D3D12_EXISTING_COLLECTION_DESC *collection = sub->pDesc;
         if (!collection->pExistingCollection ||
             (collection->NumExports && !collection->pExports))
            return false;
      } else if (sub->Type == D3D12_STATE_SUBOBJECT_TYPE_DXIL_SUBOBJECT_TO_EXPORTS_ASSOCIATION) {
         const D3D12_DXIL_SUBOBJECT_TO_EXPORTS_ASSOCIATION *assoc = sub->pDesc;
         if (assoc->NumExports && !assoc->pExports)
            return false;
      } else if (sub->Type == D3D12_STATE_SUBOBJECT_TYPE_SUBOBJECT_TO_EXPORTS_ASSOCIATION) {
         const D3D12_SUBOBJECT_TO_EXPORTS_ASSOCIATION *assoc = sub->pDesc;
         if (!assoc || !assoc->pSubobjectToAssociate ||
             (assoc->NumExports && !assoc->pExports))
            return false;
         bool found = false;
         for (UINT k = 0; k < desc->NumSubobjects; k++) {
            const D3D12_STATE_SUBOBJECT *target = &desc->pSubobjects[k];
            if (k != i && target == assoc->pSubobjectToAssociate &&
                target->Type != D3D12_STATE_SUBOBJECT_TYPE_SUBOBJECT_TO_EXPORTS_ASSOCIATION &&
                target->Type != D3D12_STATE_SUBOBJECT_TYPE_DXIL_SUBOBJECT_TO_EXPORTS_ASSOCIATION)
               found = true;
         }
         if (!found)
            return false;
      } else if (sub->Type == D3D12_STATE_SUBOBJECT_TYPE_GENERIC_PROGRAM) {
         const D3D12_GENERIC_PROGRAM_DESC *prog = sub->pDesc;
         if (!prog || (prog->NumExports && !prog->pExports) ||
             (prog->NumSubobjects && !prog->ppSubobjects))
            return false;
         for (UINT m = 0; m < prog->NumSubobjects; m++) {
            bool found = false;
            for (UINT k = 0; k < desc->NumSubobjects; k++)
               if (k != i && prog->ppSubobjects[m] == &desc->pSubobjects[k] &&
                   desc->pSubobjects[k].Type != D3D12_STATE_SUBOBJECT_TYPE_SUBOBJECT_TO_EXPORTS_ASSOCIATION &&
                   desc->pSubobjects[k].Type != D3D12_STATE_SUBOBJECT_TYPE_DXIL_SUBOBJECT_TO_EXPORTS_ASSOCIATION)
                  found = true;
            if (!found)
               return false;
         }
      }
   }
   return true;
}


struct npt_dxr_alloc {
   struct npt_dxr_alloc *next;
   uint64_t data[];
};

static inline void
npt_d3d12_free_state_object_clone(struct npt_dxr_alloc *alloc)
{
   while (alloc) {
      struct npt_dxr_alloc *next = alloc->next;
      free(alloc);
      alloc = next;
   }
}

static inline void *
npt_dxr_copy(struct npt_dxr_alloc **alloc, const void *src, size_t count,
             size_t size, HRESULT *hr)
{
   if (!count || *hr != 0)
      return NULL;
   if (!src) {
      *hr = NPT_E_INVALIDARG;
      return NULL;
   }
   if (size > (SIZE_MAX - sizeof(struct npt_dxr_alloc)) / count) {
      *hr = NPT_E_OUTOFMEMORY;
      return NULL;
   }
   struct npt_dxr_alloc *block = malloc(sizeof(*block) + count * size);
   if (!block) {
      *hr = NPT_E_OUTOFMEMORY;
      return NULL;
   }
   block->next = *alloc;
   *alloc = block;
   memcpy(block->data, src, count * size);
   return block->data;
}

static inline const WCHAR *
npt_dxr_wstring(struct npt_dxr_alloc **alloc, const WCHAR *src, HRESULT *hr)
{
   if (!src || *hr != 0)
      return NULL;
   size_t len = 0;
   while (src[len])
      len++;
   return npt_dxr_copy(alloc, src, len + 1, sizeof(*src), hr);
}

static inline const CHAR *
npt_dxr_string(struct npt_dxr_alloc **alloc, const CHAR *src, HRESULT *hr)
{
   if (!src || *hr != 0)
      return NULL;
   return npt_dxr_copy(alloc, src, strlen((const char *)src) + 1, sizeof(*src), hr);
}

static inline const WCHAR **
npt_dxr_export_names(struct npt_dxr_alloc **alloc, const WCHAR **src,
                     UINT count, HRESULT *hr)
{
   const WCHAR **dst = npt_dxr_copy(alloc, src, count, sizeof(*src), hr);
   for (UINT i = 0; dst && i < count; i++)
      dst[i] = npt_dxr_wstring(alloc, dst[i], hr);
   return dst;
}

static inline const D3D12_EXPORT_DESC *
npt_dxr_exports(struct npt_dxr_alloc **alloc, const D3D12_EXPORT_DESC *src,
                UINT count, HRESULT *hr)
{
   D3D12_EXPORT_DESC *dst = npt_dxr_copy(alloc, src, count, sizeof(*src), hr);
   for (UINT i = 0; dst && i < count; i++) {
      dst[i].Name = npt_dxr_wstring(alloc, dst[i].Name, hr);
      dst[i].ExportToRename = npt_dxr_wstring(alloc, dst[i].ExportToRename, hr);
   }
   return dst;
}

static inline D3D12_NODE_ID *
npt_dxr_node_ids(struct npt_dxr_alloc **alloc, const D3D12_NODE_ID *src,
                 UINT count, HRESULT *hr)
{
   D3D12_NODE_ID *dst = npt_dxr_copy(alloc, src, count, sizeof(*src), hr);
   for (UINT i = 0; dst && i < count; i++)
      dst[i].Name = npt_dxr_wstring(alloc, dst[i].Name, hr);
   return dst;
}

static inline const D3D12_NODE_OUTPUT_OVERRIDES *
npt_dxr_output_overrides(struct npt_dxr_alloc **alloc,
                         const D3D12_NODE_OUTPUT_OVERRIDES *src,
                         UINT count, HRESULT *hr)
{
   if (count && !src && *hr == 0) {
      *hr = NPT_E_INVALIDARG;
      return NULL;
   }
   D3D12_NODE_OUTPUT_OVERRIDES *dst = npt_dxr_copy(alloc, src, count, sizeof(*src), hr);
   for (UINT i = 0; dst && i < count; i++) {
      dst[i].pNewName = dst[i].pNewName ? npt_dxr_node_ids(alloc, dst[i].pNewName, 1, hr) : NULL;
#define NPT_DXR_OPTIONAL(field) \
      dst[i].field = dst[i].field ? npt_dxr_copy(alloc, dst[i].field, 1, sizeof(*dst[i].field), hr) : NULL
      NPT_DXR_OPTIONAL(pAllowSparseNodes);
      NPT_DXR_OPTIONAL(pMaxRecords);
      NPT_DXR_OPTIONAL(pMaxRecordsSharedWithOutputIndex);
#undef NPT_DXR_OPTIONAL
   }
   return dst;
}

/* Clone each optional pointer in an override, including nested node IDs. */
#define NPT_DXR_CLONE_OVERRIDES(member, ctype, extra) do { \
   const ctype *source = node->Shader.member; \
   ctype *o = source ? npt_dxr_copy(alloc, source, 1, sizeof(*source), hr) : NULL; \
   node->Shader.member = o; \
   if (o) { \
      o->pLocalRootArgumentsTableIndex = o->pLocalRootArgumentsTableIndex ? npt_dxr_copy(alloc, o->pLocalRootArgumentsTableIndex, 1, sizeof(*o->pLocalRootArgumentsTableIndex), hr) : NULL; \
      o->pProgramEntry = o->pProgramEntry ? npt_dxr_copy(alloc, o->pProgramEntry, 1, sizeof(*o->pProgramEntry), hr) : NULL; \
      o->pNewName = o->pNewName ? npt_dxr_node_ids(alloc, o->pNewName, 1, hr) : NULL; \
      o->pShareInputOf = o->pShareInputOf ? npt_dxr_node_ids(alloc, o->pShareInputOf, 1, hr) : NULL; \
      o->pOutputOverrides = npt_dxr_output_overrides(alloc, o->pOutputOverrides, o->NumOutputOverrides, hr); \
      extra \
   } \
} while (0)

static inline void
npt_dxr_clone_node(struct npt_dxr_alloc **alloc, D3D12_NODE *node, HRESULT *hr)
{
   if (node->NodeType != D3D12_NODE_TYPE_SHADER) {
      *hr = NPT_E_INVALIDARG;
      return;
   }
   node->Shader.Shader = npt_dxr_wstring(alloc, node->Shader.Shader, hr);
   switch (node->Shader.OverridesType) {
   case D3D12_NODE_OVERRIDES_TYPE_NONE:
      node->Shader.pBroadcastingLaunchOverrides = NULL;
      break;
   case D3D12_NODE_OVERRIDES_TYPE_BROADCASTING_LAUNCH:
      NPT_DXR_CLONE_OVERRIDES(pBroadcastingLaunchOverrides, D3D12_BROADCASTING_LAUNCH_OVERRIDES,
         o->pDispatchGrid = o->pDispatchGrid ? npt_dxr_copy(alloc, o->pDispatchGrid, 3, sizeof(*o->pDispatchGrid), hr) : NULL;
         o->pMaxDispatchGrid = o->pMaxDispatchGrid ? npt_dxr_copy(alloc, o->pMaxDispatchGrid, 3, sizeof(*o->pMaxDispatchGrid), hr) : NULL;);
      break;
   case D3D12_NODE_OVERRIDES_TYPE_COALESCING_LAUNCH:
      NPT_DXR_CLONE_OVERRIDES(pCoalescingLaunchOverrides, D3D12_COALESCING_LAUNCH_OVERRIDES, );
      break;
   case D3D12_NODE_OVERRIDES_TYPE_THREAD_LAUNCH:
      NPT_DXR_CLONE_OVERRIDES(pThreadLaunchOverrides, D3D12_THREAD_LAUNCH_OVERRIDES, );
      break;
   case D3D12_NODE_OVERRIDES_TYPE_COMMON_COMPUTE:
      NPT_DXR_CLONE_OVERRIDES(pCommonComputeNodeOverrides, D3D12_COMMON_COMPUTE_NODE_OVERRIDES, );
      break;
   default:
      *hr = NPT_E_INVALIDARG;
   }
}
#undef NPT_DXR_CLONE_OVERRIDES

/* The returned descriptor and all its owned data live in the allocation list. */
static inline HRESULT
npt_d3d12_clone_state_object_desc(const D3D12_STATE_OBJECT_DESC *src,
                                  D3D12_STATE_OBJECT_DESC **out,
                                  struct npt_dxr_alloc **alloc)
{
   *out = NULL;
   *alloc = NULL;
   if (!src)
      return NPT_E_INVALIDARG;
   D3D12_STATE_OBJECT_TYPE type = src->Type;
   UINT count = src->NumSubobjects;
   const D3D12_STATE_SUBOBJECT *original = src->pSubobjects;
   if ((type != D3D12_STATE_OBJECT_TYPE_COLLECTION &&
        type != D3D12_STATE_OBJECT_TYPE_RAYTRACING_PIPELINE &&
        type != D3D12_STATE_OBJECT_TYPE_EXECUTABLE) || (count && !original))
      return NPT_E_INVALIDARG;

   HRESULT hr = 0;
   D3D12_STATE_OBJECT_DESC snapshot = { type, count, NULL };
   D3D12_STATE_OBJECT_DESC *desc = npt_dxr_copy(alloc, &snapshot, 1, sizeof(snapshot), &hr);
   /* Allocate the array without reading subobject fields a second time. */
   D3D12_STATE_SUBOBJECT *subs = NULL;
   if (count) {
      if (sizeof(*subs) > (SIZE_MAX - sizeof(struct npt_dxr_alloc)) / count) {
         hr = NPT_E_OUTOFMEMORY;
      } else {
         struct npt_dxr_alloc *block = calloc(1, sizeof(*block) + count * sizeof(*subs));
         if (!block) hr = NPT_E_OUTOFMEMORY;
         else { block->next = *alloc; *alloc = block; subs = (void *)block->data; }
      }
   }
   if (hr != 0) goto fail;
   desc->pSubobjects = subs;

   for (UINT i = 0; i < count; i++) {
      D3D12_STATE_SUBOBJECT_TYPE st = original[i].Type;
      const void *payload = original[i].pDesc;
      size_t size = 0;
      if (!payload) { hr = NPT_E_INVALIDARG; goto fail; }
      subs[i].Type = st;
      switch (st) {
#define NPT_DXR_SIZE(name, ctype) case D3D12_STATE_SUBOBJECT_TYPE_##name: size = sizeof(ctype); break
      NPT_DXR_SIZE(STATE_OBJECT_CONFIG, D3D12_STATE_OBJECT_CONFIG);
      NPT_DXR_SIZE(GLOBAL_ROOT_SIGNATURE, D3D12_GLOBAL_ROOT_SIGNATURE);
      NPT_DXR_SIZE(LOCAL_ROOT_SIGNATURE, D3D12_LOCAL_ROOT_SIGNATURE);
      NPT_DXR_SIZE(NODE_MASK, D3D12_NODE_MASK);
      NPT_DXR_SIZE(DXIL_LIBRARY, D3D12_DXIL_LIBRARY_DESC);
      NPT_DXR_SIZE(EXISTING_COLLECTION, D3D12_EXISTING_COLLECTION_DESC);
      NPT_DXR_SIZE(SUBOBJECT_TO_EXPORTS_ASSOCIATION, D3D12_SUBOBJECT_TO_EXPORTS_ASSOCIATION);
      NPT_DXR_SIZE(DXIL_SUBOBJECT_TO_EXPORTS_ASSOCIATION, D3D12_DXIL_SUBOBJECT_TO_EXPORTS_ASSOCIATION);
      NPT_DXR_SIZE(RAYTRACING_SHADER_CONFIG, D3D12_RAYTRACING_SHADER_CONFIG);
      NPT_DXR_SIZE(RAYTRACING_PIPELINE_CONFIG, D3D12_RAYTRACING_PIPELINE_CONFIG);
      NPT_DXR_SIZE(HIT_GROUP, D3D12_HIT_GROUP_DESC);
      NPT_DXR_SIZE(RAYTRACING_PIPELINE_CONFIG1, D3D12_RAYTRACING_PIPELINE_CONFIG1);
      NPT_DXR_SIZE(WORK_GRAPH, D3D12_WORK_GRAPH_DESC);
      NPT_DXR_SIZE(STREAM_OUTPUT, D3D12_STREAM_OUTPUT_DESC);
      NPT_DXR_SIZE(BLEND, D3D12_BLEND_DESC);
      NPT_DXR_SIZE(SAMPLE_MASK, UINT);
      NPT_DXR_SIZE(RASTERIZER, D3D12_RASTERIZER_DESC);
      NPT_DXR_SIZE(DEPTH_STENCIL, D3D12_DEPTH_STENCIL_DESC);
      NPT_DXR_SIZE(INPUT_LAYOUT, D3D12_INPUT_LAYOUT_DESC);
      NPT_DXR_SIZE(IB_STRIP_CUT_VALUE, D3D12_INDEX_BUFFER_STRIP_CUT_VALUE);
      NPT_DXR_SIZE(PRIMITIVE_TOPOLOGY, D3D12_PRIMITIVE_TOPOLOGY_TYPE);
      NPT_DXR_SIZE(RENDER_TARGET_FORMATS, D3D12_RT_FORMAT_ARRAY);
      NPT_DXR_SIZE(DEPTH_STENCIL_FORMAT, DXGI_FORMAT);
      NPT_DXR_SIZE(SAMPLE_DESC, DXGI_SAMPLE_DESC);
      NPT_DXR_SIZE(FLAGS, D3D12_PIPELINE_STATE_FLAGS);
      NPT_DXR_SIZE(DEPTH_STENCIL1, D3D12_DEPTH_STENCIL_DESC1);
      NPT_DXR_SIZE(VIEW_INSTANCING, D3D12_VIEW_INSTANCING_DESC);
      NPT_DXR_SIZE(DEPTH_STENCIL2, D3D12_DEPTH_STENCIL_DESC2);
      NPT_DXR_SIZE(GENERIC_PROGRAM, D3D12_GENERIC_PROGRAM_DESC);
#undef NPT_DXR_SIZE
      default: hr = NPT_E_INVALIDARG; goto fail;
      }
      void *copy = npt_dxr_copy(alloc, payload, 1, size, &hr);
      if (!copy) goto fail;
      subs[i].pDesc = copy;
      switch (st) {
      case D3D12_STATE_SUBOBJECT_TYPE_DXIL_LIBRARY: {
         D3D12_DXIL_LIBRARY_DESC *d = copy;
         if ((d->DXILLibrary.BytecodeLength && !d->DXILLibrary.pShaderBytecode) ||
             d->DXILLibrary.BytecodeLength > (256u << 20)) {
            hr = NPT_E_INVALIDARG;
            break;
         }
         d->DXILLibrary.pShaderBytecode = npt_dxr_copy(alloc, d->DXILLibrary.pShaderBytecode,
                                                      d->DXILLibrary.BytecodeLength, 1, &hr);
         d->pExports = npt_dxr_exports(alloc, d->pExports, d->NumExports, &hr);
         break;
      }
      case D3D12_STATE_SUBOBJECT_TYPE_EXISTING_COLLECTION: {
         D3D12_EXISTING_COLLECTION_DESC *d = copy;
         if (!d->pExistingCollection) { hr = NPT_E_INVALIDARG; break; }
         d->pExports = npt_dxr_exports(alloc, d->pExports, d->NumExports, &hr);
         break;
      }
      case D3D12_STATE_SUBOBJECT_TYPE_SUBOBJECT_TO_EXPORTS_ASSOCIATION: {
         D3D12_SUBOBJECT_TO_EXPORTS_ASSOCIATION *d = copy;
         d->pExports = npt_dxr_export_names(alloc, d->pExports, d->NumExports, &hr);
         break;
      }
      case D3D12_STATE_SUBOBJECT_TYPE_DXIL_SUBOBJECT_TO_EXPORTS_ASSOCIATION: {
         D3D12_DXIL_SUBOBJECT_TO_EXPORTS_ASSOCIATION *d = copy;
         d->SubobjectToAssociate = npt_dxr_wstring(alloc, d->SubobjectToAssociate, &hr);
         d->pExports = npt_dxr_export_names(alloc, d->pExports, d->NumExports, &hr);
         break;
      }
      case D3D12_STATE_SUBOBJECT_TYPE_HIT_GROUP: {
         D3D12_HIT_GROUP_DESC *d = copy;
         d->HitGroupExport = npt_dxr_wstring(alloc, d->HitGroupExport, &hr);
         d->AnyHitShaderImport = npt_dxr_wstring(alloc, d->AnyHitShaderImport, &hr);
         d->ClosestHitShaderImport = npt_dxr_wstring(alloc, d->ClosestHitShaderImport, &hr);
         d->IntersectionShaderImport = npt_dxr_wstring(alloc, d->IntersectionShaderImport, &hr);
         break;
      }
      case D3D12_STATE_SUBOBJECT_TYPE_WORK_GRAPH: {
         D3D12_WORK_GRAPH_DESC *d = copy;
         if ((d->NumEntrypoints && !d->pEntrypoints) ||
             (d->NumExplicitlyDefinedNodes && !d->pExplicitlyDefinedNodes)) {
            hr = NPT_E_INVALIDARG;
            break;
         }
         d->ProgramName = npt_dxr_wstring(alloc, d->ProgramName, &hr);
         d->pEntrypoints = npt_dxr_node_ids(alloc, d->pEntrypoints, d->NumEntrypoints, &hr);
         D3D12_NODE *nodes = npt_dxr_copy(alloc, d->pExplicitlyDefinedNodes,
                                          d->NumExplicitlyDefinedNodes, sizeof(*nodes), &hr);
         d->pExplicitlyDefinedNodes = nodes;
         for (UINT j = 0; nodes && j < d->NumExplicitlyDefinedNodes && hr == 0; j++)
            npt_dxr_clone_node(alloc, &nodes[j], &hr);
         break;
      }
      case D3D12_STATE_SUBOBJECT_TYPE_GENERIC_PROGRAM: {
         D3D12_GENERIC_PROGRAM_DESC *d = copy;
         d->ProgramName = npt_dxr_wstring(alloc, d->ProgramName, &hr);
         d->pExports = npt_dxr_export_names(alloc, d->pExports, d->NumExports, &hr);
         d->ppSubobjects = npt_dxr_copy(alloc, d->ppSubobjects, d->NumSubobjects, sizeof(*d->ppSubobjects), &hr);
         break;
      }
      case D3D12_STATE_SUBOBJECT_TYPE_INPUT_LAYOUT: {
         D3D12_INPUT_LAYOUT_DESC *d = copy;
         D3D12_INPUT_ELEMENT_DESC *a = npt_dxr_copy(alloc, d->pInputElementDescs, d->NumElements, sizeof(*a), &hr);
         d->pInputElementDescs = a;
         for (UINT j = 0; a && j < d->NumElements; j++)
            a[j].SemanticName = npt_dxr_string(alloc, a[j].SemanticName, &hr);
         break;
      }
      case D3D12_STATE_SUBOBJECT_TYPE_STREAM_OUTPUT: {
         D3D12_STREAM_OUTPUT_DESC *d = copy;
         D3D12_SO_DECLARATION_ENTRY *a = npt_dxr_copy(alloc, d->pSODeclaration, d->NumEntries, sizeof(*a), &hr);
         d->pSODeclaration = a;
         for (UINT j = 0; a && j < d->NumEntries; j++)
            a[j].SemanticName = npt_dxr_string(alloc, a[j].SemanticName, &hr);
         d->pBufferStrides = npt_dxr_copy(alloc, d->pBufferStrides, d->NumStrides, sizeof(*d->pBufferStrides), &hr);
         break;
      }
      case D3D12_STATE_SUBOBJECT_TYPE_VIEW_INSTANCING: {
         D3D12_VIEW_INSTANCING_DESC *d = copy;
         d->pViewInstanceLocations = npt_dxr_copy(alloc, d->pViewInstanceLocations, d->ViewInstanceCount, sizeof(*d->pViewInstanceLocations), &hr);
         break;
      }
      default: break;
      }
      if (hr != 0) goto fail;
   }
   for (UINT i = 0; i < count; i++) {
      const D3D12_STATE_SUBOBJECT **refs = NULL;
      UINT n = 0;
      if (subs[i].Type == D3D12_STATE_SUBOBJECT_TYPE_SUBOBJECT_TO_EXPORTS_ASSOCIATION) {
         D3D12_SUBOBJECT_TO_EXPORTS_ASSOCIATION *d = (void *)subs[i].pDesc;
         refs = &d->pSubobjectToAssociate;
         n = 1;
      } else if (subs[i].Type == D3D12_STATE_SUBOBJECT_TYPE_GENERIC_PROGRAM) {
         D3D12_GENERIC_PROGRAM_DESC *d = (void *)subs[i].pDesc;
         refs = d->ppSubobjects;
         n = d->NumSubobjects;
      }
      for (UINT j = 0; j < n; j++) {
         UINT k;
         for (k = 0; k < count; k++)
            if (refs[j] == &original[k]) break;
         if (k == count || k == i ||
             subs[k].Type == D3D12_STATE_SUBOBJECT_TYPE_SUBOBJECT_TO_EXPORTS_ASSOCIATION ||
             subs[k].Type == D3D12_STATE_SUBOBJECT_TYPE_DXIL_SUBOBJECT_TO_EXPORTS_ASSOCIATION) {
            hr = NPT_E_INVALIDARG;
            goto fail;
         }
         refs[j] = &subs[k];
      }
   }
   *out = desc;
   return 0;
fail:
   npt_d3d12_free_state_object_clone(*alloc);
   *alloc = NULL;
   return hr;
}

#endif
