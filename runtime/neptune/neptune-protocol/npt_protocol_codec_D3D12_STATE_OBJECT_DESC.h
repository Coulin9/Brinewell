/* Copyright 2026 Turing Software LLC
 * SPDX-License-Identifier: Apache-2.0
 * State-object references are indices into the enclosing array, not copies.
 * Generic program names and exports are followed by a count and indices;
 * recursive subobject payloads never appear on this wire path. */
#ifndef NPT_PROTOCOL_CODEC_D3D12_STATE_OBJECT_DESC_H
#define NPT_PROTOCOL_CODEC_D3D12_STATE_OBJECT_DESC_H

static inline uint32_t
npt_state_object_index(const D3D12_STATE_OBJECT_DESC *desc,
                       const D3D12_STATE_SUBOBJECT *subobject)
{
    if (desc->pSubobjects && subobject) {
        for (uint32_t i = 0; i < desc->NumSubobjects; i++)
            if (subobject == &desc->pSubobjects[i]) return i;
    }
    return UINT32_MAX;
}

static inline size_t
npt_state_exports_size(UINT count, const WCHAR * const *exports)
{
    size_t size = npt_sizeof_array_count(exports ? count : 0);
    for (UINT i = 0; exports && i < count; i++) {
        size_t bytes = exports[i] ? (npt_wcslen((const WCHAR *)exports[i]) + 1) * sizeof(WCHAR) : 0;
        size += npt_sizeof_array_count(bytes) + npt_sizeof_blob_array(exports[i], bytes);
    }
    return size;
}

static inline void
npt_state_exports_encode(struct npt_cs_encoder *enc, UINT count, const WCHAR * const *exports)
{
    npt_encode_array_count(enc, exports ? count : 0);
    for (UINT i = 0; exports && i < count; i++) {
        size_t bytes = exports[i] ? (npt_wcslen((const WCHAR *)exports[i]) + 1) * sizeof(WCHAR) : 0;
        npt_encode_array_count(enc, bytes);
        npt_encode_blob_array(enc, exports[i], bytes);
    }
}

static inline const WCHAR * *
npt_state_exports_decode(struct npt_cs_decoder *dec, UINT count)
{
    if ((size_t)(dec->end - dec->cur) < sizeof(uint64_t)) {
        npt_cs_decoder_set_fatal(dec);
        return NULL;
    }
    uint64_t n = npt_decode_array_count_unchecked(dec);
    if (n != count || n > (uint64_t)(dec->end - dec->cur) / sizeof(uint64_t)) {
        npt_cs_decoder_set_fatal(dec);
        return NULL;
    }
    if (!n) return NULL;
    const WCHAR * *exports = npt_cs_decoder_alloc_temp_array(dec, sizeof(*exports), n);
    if (!exports) return NULL;
    for (uint64_t i = 0; i < n; i++) {
        if ((size_t)(dec->end - dec->cur) < sizeof(uint64_t)) {
            npt_cs_decoder_set_fatal(dec);
            return NULL;
        }
        uint64_t bytes = npt_decode_array_count_unchecked(dec);
        if (bytes > SIZE_MAX - 3 || ((bytes + 3) & ~(uint64_t)3) > (uint64_t)(dec->end - dec->cur) || (bytes && bytes % sizeof(WCHAR))) {
            npt_cs_decoder_set_fatal(dec);
            return NULL;
        }
        exports[i] = bytes ? npt_cs_decoder_alloc_temp(dec, bytes) : NULL;
        if (bytes && !exports[i]) return NULL;
        if (bytes) npt_decode_wchar_array(dec, (WCHAR *)exports[i], bytes);
    }
    return exports;
}

/* Decode the payload using the already-read discriminator. */
static inline void
npt_state_subobject_decode_payload(struct npt_cs_decoder *dec, D3D12_STATE_SUBOBJECT *item)
{
    switch (item->Type) {
#define NPT_STATE_ARM(tag, type) \
    case tag: { \
        if (!npt_decode_simple_pointer(dec)) { npt_cs_decoder_set_fatal(dec); return; } \
        type *payload = npt_cs_decoder_alloc_temp(dec, sizeof(*payload)); \
        if (!payload) return; \
        memset(payload, 0, sizeof(*payload)); \
        item->pDesc = payload; \
        npt_decode_##type(dec, payload); \
        break; \
    }
    NPT_STATE_ARM(D3D12_STATE_SUBOBJECT_TYPE_STATE_OBJECT_CONFIG, D3D12_STATE_OBJECT_CONFIG)
    NPT_STATE_ARM(D3D12_STATE_SUBOBJECT_TYPE_GLOBAL_ROOT_SIGNATURE, D3D12_GLOBAL_ROOT_SIGNATURE)
    NPT_STATE_ARM(D3D12_STATE_SUBOBJECT_TYPE_LOCAL_ROOT_SIGNATURE, D3D12_LOCAL_ROOT_SIGNATURE)
    NPT_STATE_ARM(D3D12_STATE_SUBOBJECT_TYPE_NODE_MASK, D3D12_NODE_MASK)
    NPT_STATE_ARM(D3D12_STATE_SUBOBJECT_TYPE_DXIL_LIBRARY, D3D12_DXIL_LIBRARY_DESC)
    NPT_STATE_ARM(D3D12_STATE_SUBOBJECT_TYPE_EXISTING_COLLECTION, D3D12_EXISTING_COLLECTION_DESC)
    NPT_STATE_ARM(D3D12_STATE_SUBOBJECT_TYPE_DXIL_SUBOBJECT_TO_EXPORTS_ASSOCIATION, D3D12_DXIL_SUBOBJECT_TO_EXPORTS_ASSOCIATION)
    NPT_STATE_ARM(D3D12_STATE_SUBOBJECT_TYPE_RAYTRACING_SHADER_CONFIG, D3D12_RAYTRACING_SHADER_CONFIG)
    NPT_STATE_ARM(D3D12_STATE_SUBOBJECT_TYPE_RAYTRACING_PIPELINE_CONFIG, D3D12_RAYTRACING_PIPELINE_CONFIG)
    NPT_STATE_ARM(D3D12_STATE_SUBOBJECT_TYPE_HIT_GROUP, D3D12_HIT_GROUP_DESC)
    NPT_STATE_ARM(D3D12_STATE_SUBOBJECT_TYPE_RAYTRACING_PIPELINE_CONFIG1, D3D12_RAYTRACING_PIPELINE_CONFIG1)
    NPT_STATE_ARM(D3D12_STATE_SUBOBJECT_TYPE_WORK_GRAPH, D3D12_WORK_GRAPH_DESC)
    NPT_STATE_ARM(D3D12_STATE_SUBOBJECT_TYPE_STREAM_OUTPUT, D3D12_STREAM_OUTPUT_DESC)
    NPT_STATE_ARM(D3D12_STATE_SUBOBJECT_TYPE_BLEND, D3D12_BLEND_DESC)
    NPT_STATE_ARM(D3D12_STATE_SUBOBJECT_TYPE_SAMPLE_MASK, UINT)
    NPT_STATE_ARM(D3D12_STATE_SUBOBJECT_TYPE_RASTERIZER, D3D12_RASTERIZER_DESC)
    NPT_STATE_ARM(D3D12_STATE_SUBOBJECT_TYPE_DEPTH_STENCIL, D3D12_DEPTH_STENCIL_DESC)
    NPT_STATE_ARM(D3D12_STATE_SUBOBJECT_TYPE_INPUT_LAYOUT, D3D12_INPUT_LAYOUT_DESC)
    NPT_STATE_ARM(D3D12_STATE_SUBOBJECT_TYPE_IB_STRIP_CUT_VALUE, D3D12_INDEX_BUFFER_STRIP_CUT_VALUE)
    NPT_STATE_ARM(D3D12_STATE_SUBOBJECT_TYPE_PRIMITIVE_TOPOLOGY, D3D12_PRIMITIVE_TOPOLOGY_TYPE)
    NPT_STATE_ARM(D3D12_STATE_SUBOBJECT_TYPE_RENDER_TARGET_FORMATS, D3D12_RT_FORMAT_ARRAY)
    NPT_STATE_ARM(D3D12_STATE_SUBOBJECT_TYPE_DEPTH_STENCIL_FORMAT, DXGI_FORMAT)
    NPT_STATE_ARM(D3D12_STATE_SUBOBJECT_TYPE_SAMPLE_DESC, DXGI_SAMPLE_DESC)
    NPT_STATE_ARM(D3D12_STATE_SUBOBJECT_TYPE_FLAGS, D3D12_PIPELINE_STATE_FLAGS)
    NPT_STATE_ARM(D3D12_STATE_SUBOBJECT_TYPE_DEPTH_STENCIL1, D3D12_DEPTH_STENCIL_DESC1)
    NPT_STATE_ARM(D3D12_STATE_SUBOBJECT_TYPE_VIEW_INSTANCING, D3D12_VIEW_INSTANCING_DESC)
    NPT_STATE_ARM(D3D12_STATE_SUBOBJECT_TYPE_DEPTH_STENCIL2, D3D12_DEPTH_STENCIL_DESC2)
#undef NPT_STATE_ARM
    default: npt_cs_decoder_set_fatal(dec); return;
    }
}

static inline size_t
npt_sizeof_D3D12_STATE_OBJECT_DESC(const D3D12_STATE_OBJECT_DESC *val, int max_mode)
{
    size_t size = npt_sizeof_D3D12_STATE_OBJECT_TYPE(&val->Type, max_mode) +
        npt_sizeof_UINT(&val->NumSubobjects, max_mode) + npt_sizeof_array_count(val->NumSubobjects);
    for (UINT i = 0; val->pSubobjects && i < val->NumSubobjects; i++) {
        const D3D12_STATE_SUBOBJECT *s = &val->pSubobjects[i];
        if (s->Type == D3D12_STATE_SUBOBJECT_TYPE_SUBOBJECT_TO_EXPORTS_ASSOCIATION && s->pDesc) {
            const D3D12_SUBOBJECT_TO_EXPORTS_ASSOCIATION *a = s->pDesc;
            size += npt_sizeof_D3D12_STATE_SUBOBJECT_TYPE(&s->Type, max_mode) + npt_sizeof_simple_pointer(s->pDesc) + sizeof(uint32_t) + npt_sizeof_UINT(&a->NumExports, max_mode) + npt_state_exports_size(a->NumExports, a->pExports);
        } else if (s->Type == D3D12_STATE_SUBOBJECT_TYPE_GENERIC_PROGRAM && s->pDesc) {
            const D3D12_GENERIC_PROGRAM_DESC *p = s->pDesc;
            size_t bytes = p->ProgramName ? (npt_wcslen(p->ProgramName) + 1) * sizeof(WCHAR) : 0;
            size += npt_sizeof_D3D12_STATE_SUBOBJECT_TYPE(&s->Type, max_mode) + npt_sizeof_simple_pointer(s->pDesc) + npt_sizeof_array_count(bytes) + npt_sizeof_blob_array(p->ProgramName, bytes) + npt_sizeof_UINT(&p->NumExports, max_mode) + npt_state_exports_size(p->NumExports, p->pExports) + sizeof(uint32_t) + (size_t)p->NumSubobjects * sizeof(uint32_t);
        } else {
            size += npt_sizeof_D3D12_STATE_SUBOBJECT(s, max_mode);
        }
    }
    return size;
}

static inline void
npt_encode_D3D12_STATE_OBJECT_DESC(struct npt_cs_encoder *enc, const D3D12_STATE_OBJECT_DESC *val)
{
    npt_encode_D3D12_STATE_OBJECT_TYPE(enc, &val->Type);
    npt_encode_UINT(enc, &val->NumSubobjects);
    npt_encode_array_count(enc, npt_counted_pointer_wire_count(val->pSubobjects, val->NumSubobjects));
    for (UINT i = 0; val->pSubobjects && i < val->NumSubobjects; i++) {
        const D3D12_STATE_SUBOBJECT *s = &val->pSubobjects[i];
        if (s->Type == D3D12_STATE_SUBOBJECT_TYPE_SUBOBJECT_TO_EXPORTS_ASSOCIATION && s->pDesc) {
            const D3D12_SUBOBJECT_TO_EXPORTS_ASSOCIATION *a = s->pDesc;
            uint32_t index = npt_state_object_index(val, a->pSubobjectToAssociate);
            npt_encode_D3D12_STATE_SUBOBJECT_TYPE(enc, &s->Type);
            npt_encode_simple_pointer(enc, s->pDesc);
            npt_encode_uint32_t(enc, &index);
            npt_encode_UINT(enc, &a->NumExports);
            npt_state_exports_encode(enc, a->NumExports, a->pExports);
        } else if (s->Type == D3D12_STATE_SUBOBJECT_TYPE_GENERIC_PROGRAM && s->pDesc) {
            const D3D12_GENERIC_PROGRAM_DESC *p = s->pDesc;
            size_t bytes = p->ProgramName ? (npt_wcslen(p->ProgramName) + 1) * sizeof(WCHAR) : 0;
            npt_encode_D3D12_STATE_SUBOBJECT_TYPE(enc, &s->Type);
            npt_encode_simple_pointer(enc, s->pDesc);
            npt_encode_array_count(enc, bytes);
            npt_encode_blob_array(enc, p->ProgramName, bytes);
            npt_encode_UINT(enc, &p->NumExports);
            npt_state_exports_encode(enc, p->NumExports, p->pExports);
            npt_encode_UINT(enc, &p->NumSubobjects);
            for (UINT j = 0; j < p->NumSubobjects; j++) {
                uint32_t index = npt_state_object_index(val, p->ppSubobjects ? p->ppSubobjects[j] : NULL);
                npt_encode_uint32_t(enc, &index);
            }
        } else npt_encode_D3D12_STATE_SUBOBJECT(enc, s);
    }
}

static inline void
npt_decode_D3D12_STATE_OBJECT_DESC(struct npt_cs_decoder *dec, D3D12_STATE_OBJECT_DESC *val)
{
    uint64_t count = 0;
    if ((size_t)(dec->end - dec->cur) < 2 * sizeof(uint32_t) + sizeof(uint64_t)) {
        npt_cs_decoder_set_fatal(dec); return;
    }
    npt_decode_D3D12_STATE_OBJECT_TYPE(dec, &val->Type);
    npt_decode_UINT(dec, &val->NumSubobjects);
    bool present = npt_decode_counted_pointer_count(dec, &count);
    if ((!present && val->NumSubobjects) || count != val->NumSubobjects || count > (uint64_t)(dec->end - dec->cur) / sizeof(uint32_t)) {
        npt_cs_decoder_set_fatal(dec); return;
    }
    D3D12_STATE_SUBOBJECT *items = present ? npt_cs_decoder_alloc_temp_array(dec, sizeof(*items), count ? count : 1) : NULL;
    val->pSubobjects = items;
    if (present && !items) return;
    for (uint32_t i = 0; i < count; i++) {
        D3D12_STATE_SUBOBJECT_TYPE raw_type;
        if ((size_t)(dec->end - dec->cur) < sizeof(uint32_t) + sizeof(uint64_t)) {
            npt_cs_decoder_set_fatal(dec); return;
        }
        npt_decode_D3D12_STATE_SUBOBJECT_TYPE(dec, &raw_type);
        items[i].Type = raw_type;
        items[i].pDesc = NULL;
        if (raw_type != D3D12_STATE_SUBOBJECT_TYPE_SUBOBJECT_TO_EXPORTS_ASSOCIATION && raw_type != D3D12_STATE_SUBOBJECT_TYPE_GENERIC_PROGRAM) {
            npt_state_subobject_decode_payload(dec, &items[i]);
        } else {
            if (!npt_decode_simple_pointer(dec)) { npt_cs_decoder_set_fatal(dec); return; }
            if (raw_type == D3D12_STATE_SUBOBJECT_TYPE_SUBOBJECT_TO_EXPORTS_ASSOCIATION) {
                D3D12_SUBOBJECT_TO_EXPORTS_ASSOCIATION *a = npt_cs_decoder_alloc_temp(dec, sizeof(*a));
                uint32_t index = UINT32_MAX;
                if (!a) return;
                items[i].pDesc = a;
                if ((size_t)(dec->end - dec->cur) < 2 * sizeof(uint32_t) + sizeof(uint64_t)) {
                    npt_cs_decoder_set_fatal(dec); return;
                }
                npt_decode_uint32_t(dec, &index);
                if (index >= count) { npt_cs_decoder_set_fatal(dec); return; }
                a->pSubobjectToAssociate = &items[index];
                npt_decode_UINT(dec, &a->NumExports);
                a->pExports = npt_state_exports_decode(dec, a->NumExports);
            } else {
                D3D12_GENERIC_PROGRAM_DESC *p = npt_cs_decoder_alloc_temp(dec, sizeof(*p));
                if (!p) return;
                items[i].pDesc = p;
                if ((size_t)(dec->end - dec->cur) < sizeof(uint64_t)) { npt_cs_decoder_set_fatal(dec); return; }
                uint64_t bytes = npt_decode_array_count_unchecked(dec);
                if (bytes > SIZE_MAX - 3 || ((bytes + 3) & ~(uint64_t)3) > (uint64_t)(dec->end - dec->cur) || (bytes && bytes % sizeof(WCHAR))) { npt_cs_decoder_set_fatal(dec); return; }
                p->ProgramName = bytes ? npt_cs_decoder_alloc_temp(dec, bytes) : NULL;
                if (bytes && !p->ProgramName) return;
                if (bytes) npt_decode_wchar_array(dec, (WCHAR *)p->ProgramName, bytes);
                if ((size_t)(dec->end - dec->cur) < sizeof(uint32_t)) { npt_cs_decoder_set_fatal(dec); return; }
                npt_decode_UINT(dec, &p->NumExports);
                p->pExports = npt_state_exports_decode(dec, p->NumExports);
#if NPT_CODEC_IS_HOST
                if (npt_cs_decoder_get_fatal(dec)) return;
#endif
                if ((size_t)(dec->end - dec->cur) < sizeof(uint32_t)) { npt_cs_decoder_set_fatal(dec); return; }
                npt_decode_UINT(dec, &p->NumSubobjects);
                if (p->NumSubobjects > (size_t)(dec->end - dec->cur) / sizeof(uint32_t)) { npt_cs_decoder_set_fatal(dec); return; }
                const D3D12_STATE_SUBOBJECT **refs = p->NumSubobjects ? npt_cs_decoder_alloc_temp_array(dec, sizeof(*refs), p->NumSubobjects) : NULL;
                p->ppSubobjects = refs;
                if (p->NumSubobjects && !refs) return;
                for (UINT j = 0; j < p->NumSubobjects; j++) {
                    uint32_t index = UINT32_MAX;
                    npt_decode_uint32_t(dec, &index);
                    if (index >= count) { npt_cs_decoder_set_fatal(dec); return; }
                    refs[j] = &items[index];
                }
            }
        }
#if NPT_CODEC_IS_HOST
        if (npt_cs_decoder_get_fatal(dec)) return;
#endif
    }
    /* Resolve targets only after every discriminator has been decoded. */
    for (uint32_t i = 0; i < count; i++) {
        if (items[i].Type == D3D12_STATE_SUBOBJECT_TYPE_SUBOBJECT_TO_EXPORTS_ASSOCIATION) {
            const D3D12_SUBOBJECT_TO_EXPORTS_ASSOCIATION *a = items[i].pDesc;
            const D3D12_STATE_SUBOBJECT *target = a->pSubobjectToAssociate;
            if (target == &items[i] || target->Type == D3D12_STATE_SUBOBJECT_TYPE_SUBOBJECT_TO_EXPORTS_ASSOCIATION || target->Type == D3D12_STATE_SUBOBJECT_TYPE_DXIL_SUBOBJECT_TO_EXPORTS_ASSOCIATION) {
                npt_cs_decoder_set_fatal(dec); return;
            }
        } else if (items[i].Type == D3D12_STATE_SUBOBJECT_TYPE_GENERIC_PROGRAM) {
            const D3D12_GENERIC_PROGRAM_DESC *p = items[i].pDesc;
            for (UINT j = 0; j < p->NumSubobjects; j++) {
                const D3D12_STATE_SUBOBJECT *target = p->ppSubobjects[j];
                if (target == &items[i] || target->Type == D3D12_STATE_SUBOBJECT_TYPE_SUBOBJECT_TO_EXPORTS_ASSOCIATION || target->Type == D3D12_STATE_SUBOBJECT_TYPE_DXIL_SUBOBJECT_TO_EXPORTS_ASSOCIATION) {
                    npt_cs_decoder_set_fatal(dec); return;
                }
            }
        }
    }
}

#if NPT_CODEC_IS_HOST
static inline void
npt_replace_D3D12_STATE_OBJECT_DESC_handle(struct npt_dispatch_context *ctx, D3D12_STATE_OBJECT_DESC *val)
{
    for (UINT i = 0; val->pSubobjects && i < val->NumSubobjects; i++) {
        D3D12_STATE_SUBOBJECT *s = (D3D12_STATE_SUBOBJECT *)&val->pSubobjects[i];
        if (s->Type != D3D12_STATE_SUBOBJECT_TYPE_SUBOBJECT_TO_EXPORTS_ASSOCIATION && s->Type != D3D12_STATE_SUBOBJECT_TYPE_GENERIC_PROGRAM)
            npt_replace_D3D12_STATE_SUBOBJECT_handle(ctx, s);
    }
}
#endif
#endif
