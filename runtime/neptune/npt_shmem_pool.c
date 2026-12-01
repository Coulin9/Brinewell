/*
 * Copyright 2026 Turing Software LLC
 * SPDX-License-Identifier: MIT
 */

#include "npt_shmem_pool.h"

/* Requests larger than max_chunk_size bypass the retained bump chunk and
 * get an exact page-aligned dedicated shmem so a single huge upload cannot
 * pin a giant power-of-two chunk in the pool until device teardown. */
#define NPT_SHMEM_POOL_MAX_RETAIN_CHUNK (4u * 1024u * 1024u)
#define NPT_SHMEM_POOL_PAGE_SIZE        4096u

void
npt_shmem_pool_init(struct npt_shmem_pool *pool, size_t min_alloc_size)
{
   memset(pool, 0, sizeof(*pool));
   pool->min_alloc_size = 1;
   while (pool->min_alloc_size < min_alloc_size)
      pool->min_alloc_size <<= 1;
   pool->max_chunk_size = pool->min_alloc_size > NPT_SHMEM_POOL_MAX_RETAIN_CHUNK
      ? pool->min_alloc_size : NPT_SHMEM_POOL_MAX_RETAIN_CHUNK;
   mtx_init(&pool->mutex, mtx_plain);
}

void
npt_shmem_pool_fini(struct npt_renderer *renderer,
                    struct npt_shmem_pool *pool)
{
   if (pool->shmem)
      npt_renderer_shmem_unref(renderer, pool->shmem);
   mtx_destroy(&pool->mutex);
}

size_t
npt_shmem_pool_trim(struct npt_renderer *renderer,
                    struct npt_shmem_pool *pool)
{
   struct npt_renderer_shmem *drop = NULL;
   size_t dropped_bytes = 0;

   mtx_lock(&pool->mutex);
   if (pool->shmem) {
      drop = pool->shmem;
      dropped_bytes = pool->size;
      pool->shmem = NULL;
      pool->size = 0;
      pool->used = 0;
   }
   mtx_unlock(&pool->mutex);

   if (drop)
      npt_renderer_shmem_unref(renderer, drop);
   return dropped_bytes;
}

static bool
npt_shmem_pool_grow_locked(struct npt_renderer *renderer,
                           struct npt_shmem_pool *pool,
                           size_t size)
{
   size_t alloc_size = pool->min_alloc_size;
   while (alloc_size < size) {
      alloc_size <<= 1;
      if (!alloc_size)
         return false;
   }

   struct npt_renderer_shmem *shmem =
      npt_renderer_shmem_create(renderer, alloc_size);
   if (!shmem) {
      npt_log("shmem pool: failed to allocate %zu bytes", alloc_size);
      return false;
   }

   if (pool->shmem)
      npt_renderer_shmem_unref(renderer, pool->shmem);

   pool->shmem = shmem;
   pool->size = alloc_size;
   pool->used = 0;
   return true;
}

struct npt_renderer_shmem *
npt_shmem_pool_alloc(struct npt_renderer *renderer,
                     struct npt_shmem_pool *pool,
                     size_t size, size_t *out_offset)
{
   if (size > pool->max_chunk_size) {
      if (size > SIZE_MAX - (NPT_SHMEM_POOL_PAGE_SIZE - 1u))
         return NULL;
      const size_t alloc_size =
         (size + (NPT_SHMEM_POOL_PAGE_SIZE - 1u)) &
         ~(size_t)(NPT_SHMEM_POOL_PAGE_SIZE - 1u);
      struct npt_renderer_shmem *dedicated =
         npt_renderer_shmem_create(renderer, alloc_size);
      if (!dedicated) {
         npt_log("shmem pool: failed to allocate dedicated %zu bytes",
                 alloc_size);
         return NULL;
      }
      *out_offset = 0;
      return dedicated;
   }

   mtx_lock(&pool->mutex);

   if (size > pool->size - pool->used) {
      if (!npt_shmem_pool_grow_locked(renderer, pool, size)) {
         mtx_unlock(&pool->mutex);
         return NULL;
      }
   }

   struct npt_renderer_shmem *shmem =
      npt_renderer_shmem_ref(renderer, pool->shmem);
   *out_offset = pool->used;
   pool->used += size;
   pool->used = (pool->used + 7) & ~(size_t)7;

   mtx_unlock(&pool->mutex);
   return shmem;
}
