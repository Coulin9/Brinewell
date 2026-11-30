/* Copyright 2026 Turing Software LLC
 * SPDX-License-Identifier: MIT
 */
#include "npt_api_trace.h"
#include "npt_com.h"
#include "npt_overrides.h"
#include "neptune-protocol/npt_protocol_client_id3d12stateobjectproperties.h"
#include "neptune-protocol/npt_protocol_defs.h"

struct shader_identifier_entry {
   struct shader_identifier_entry *next;
   _Alignas(8) uint8_t identifier[32];
   WCHAR name[];
};

struct shader_identifier_cache {
   mtx_t lock;
   struct shader_identifier_entry *head;
};

static void
shader_identifier_cache_destroy(void *ptr)
{
   struct shader_identifier_cache *cache = ptr;
   struct shader_identifier_entry *entry = cache->head;
   while (entry) {
      struct shader_identifier_entry *next = entry->next;
      free(entry);
      entry = next;
   }
   mtx_destroy(&cache->lock);
   free(cache);
}

static void
shader_identifier_cache_init(struct npt_com_base *com,
                             struct npt_device *dev, uint64_t id)
{
   (void)dev;
   (void)id;
   struct shader_identifier_cache *cache = com->aux;
   if (mtx_init(&cache->lock, mtx_plain) != thrd_success) {
      free(cache);
      com->aux = NULL;
      return;
   }
   com->aux_destroy = shader_identifier_cache_destroy;
}

static struct shader_identifier_entry *
shader_identifier_find(struct shader_identifier_cache *cache, const WCHAR *name)
{
   for (struct shader_identifier_entry *entry = cache->head; entry; entry = entry->next) {
      const WCHAR *a = entry->name, *b = name;
      while (*a && *a == *b) { ++a; ++b; }
      if (*a == *b)
         return entry;
   }
   return NULL;
}

static void *NPT_STDMETHODCALLTYPE
shader_identifier_get_impl(void *self, const WCHAR *name)
{
   if (!self || !name)
      return NULL;
   struct npt_com_base *base = self;
   struct npt_com_base *owner = base->identity ? base->identity : base;
   struct shader_identifier_cache *cache =
      npt_com_family_aux(owner, shader_identifier_cache_destroy);
   if (!cache)
      return NULL;
   mtx_lock(&cache->lock);
   struct shader_identifier_entry *entry = shader_identifier_find(cache, name);
   mtx_unlock(&cache->lock);
   if (entry)
      return entry->identifier;

   uint8_t raw[32];
   if (!npt_client_ID3D12StateObjectProperties_FetchShaderIdentifier(self, name, raw))
      return NULL;
   size_t len = 0;
   while (name[len]) ++len;
   if (len > (SIZE_MAX - sizeof(*entry)) / sizeof(WCHAR) - 1)
      return NULL;
   struct shader_identifier_entry *fresh = malloc(sizeof(*fresh) + (len + 1) * sizeof(WCHAR));
   if (!fresh)
      return NULL;
   memcpy(fresh->name, name, (len + 1) * sizeof(WCHAR));
   memcpy(fresh->identifier, raw, sizeof(raw));
   mtx_lock(&cache->lock);
   entry = shader_identifier_find(cache, name);
   if (entry) {
      free(fresh);
   } else {
      fresh->next = cache->head;
      cache->head = fresh;
      entry = fresh;
   }
   mtx_unlock(&cache->lock);
   return entry->identifier;
}

#ifndef NPT_SHADER_CACHE_TEST
static const char *
trace_export_name(const WCHAR *name, char *buffer, int size)
{
   if (!name)
      return "<null>";
   if (!WideCharToMultiByte(CP_UTF8, 0, name, -1, buffer, size, NULL, NULL))
      return "<conversion-failed-or-name-too-long>";
   for (char *p = buffer; *p; p++)
      if (*p == '\n' || *p == '\r') *p = ' ';
   return buffer;
}
#endif

static void *NPT_STDMETHODCALLTYPE
shader_identifier_get(void *self, const WCHAR *name)
{
   void *identifier = shader_identifier_get_impl(self, name);
#ifndef NPT_SHADER_CACHE_TEST
   if (npt_api_trace_enabled()) {
      char text[1024];
      NPT_API_TRACE("api=ID3D12StateObjectProperties::GetShaderIdentifier name=%s hit=%u",
                    trace_export_name(name, text, sizeof(text)), identifier != NULL);
   }
#endif
   return identifier;
}

static const GUID *const stateobject12_tiers[] = {
   &NPT_IID_ID3D12StateObject, NULL,
};
static const GUID *const stateobjectproperties12_tiers[] = {
   &NPT_IID_ID3D12StateObjectProperties,
   &NPT_IID_ID3D12StateObjectProperties1, NULL,
};

#ifndef NPT_SHADER_CACHE_TEST
void
npt_d3d12_shader_identifier_init(void)
{
   npt_com_register_family(stateobject12_tiers, sizeof(struct shader_identifier_cache),
                           shader_identifier_cache_init);
   npt_com_register_family(stateobjectproperties12_tiers, sizeof(struct shader_identifier_cache),
                           shader_identifier_cache_init);
   npt_id3d12stateobjectproperties_override_GetShaderIdentifier(shader_identifier_get);
}
#endif
