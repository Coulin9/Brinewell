/*
 * Unit test for Neptune shmem pool oversized-bypass and low-memory trim.
 */
#include <assert.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../npt_shmem_pool.c"

void npt_log_impl(const char *fmt, ...)
{
   (void)fmt;
}

static uint32_t g_live_shmems;
static uint32_t g_created_shmems;
static size_t g_last_alloc_size;

static struct npt_renderer_shmem *
fake_create(struct npt_renderer *r, size_t size)
{
   (void)r;
   struct npt_renderer_shmem *s = calloc(1, sizeof(*s));
   assert(s);
   npt_refcount_init(&s->refcount);
   s->size = size;
   s->res_id = ++g_created_shmems;
   g_live_shmems++;
   g_last_alloc_size = size;
   return s;
}

static void
fake_destroy(struct npt_renderer *r, struct npt_renderer_shmem *s)
{
   (void)r;
   assert(g_live_shmems > 0);
   g_live_shmems--;
   free(s);
}

int
main(void)
{
   struct npt_renderer renderer;
   memset(&renderer, 0, sizeof(renderer));
   renderer.shmem_ops.create = fake_create;
   renderer.shmem_ops.destroy = fake_destroy;

   struct npt_shmem_pool pool;
   npt_shmem_pool_init(&pool, 64 * 1024);
   assert(pool.min_alloc_size == 64 * 1024);
   assert(pool.max_chunk_size == 4 * 1024 * 1024);

   /* 1. Small allocations share the warm pool chunk. */
   size_t off1 = 1, off2 = 1;
   struct npt_renderer_shmem *s1 = npt_shmem_pool_alloc(&renderer, &pool, 100, &off1);
   struct npt_renderer_shmem *s2 = npt_shmem_pool_alloc(&renderer, &pool, 200, &off2);
   assert(s1 && s2 && s1 == s2);
   assert(off1 == 0 && off2 == 104);
   assert(g_live_shmems == 1);
   assert(pool.shmem == s1);

   /* 2. Oversized allocation (> max_chunk_size) gets exact 4 KiB-aligned
    * dedicated shmem without replacing or poisoning the warm pool chunk. */
   size_t off_big = 999;
   const size_t req_big = (5 * 1024 * 1024) + 123;
   struct npt_renderer_shmem *s_big = npt_shmem_pool_alloc(&renderer, &pool, req_big, &off_big);
   assert(s_big && s_big != s1);
   assert(off_big == 0);
   assert(g_last_alloc_size == ((req_big + 4095u) & ~(size_t)4095u));
   assert(pool.shmem == s1);
   assert(g_live_shmems == 2);

   /* Dropping caller ref frees dedicated shmem immediately. */
   npt_renderer_shmem_unref(&renderer, s_big);
   assert(g_live_shmems == 1);

   /* 3. Trim drops the pool's retained reference while caller refs stay valid. */
   size_t trimmed = npt_shmem_pool_trim(&renderer, &pool);
   assert(trimmed == 64 * 1024);
   assert(pool.shmem == NULL && pool.size == 0 && pool.used == 0);
   assert(g_live_shmems == 1); /* s1/s2 callers still hold refs */

   /* Second trim on empty pool is a no-op. */
   assert(npt_shmem_pool_trim(&renderer, &pool) == 0);

   /* Dropping caller refs now frees the trimmed chunk completely. */
   npt_renderer_shmem_unref(&renderer, s1);
   npt_renderer_shmem_unref(&renderer, s2);
   assert(g_live_shmems == 0);

   /* 4. Pool re-grows cleanly after trim. */
   size_t off3 = 99;
   struct npt_renderer_shmem *s3 = npt_shmem_pool_alloc(&renderer, &pool, 128, &off3);
   assert(s3 && off3 == 0 && g_live_shmems == 1);
   npt_renderer_shmem_unref(&renderer, s3);

   npt_shmem_pool_fini(&renderer, &pool);
   assert(g_live_shmems == 0);

   puts("PASS shmem_pool_trim_test");
   return 0;
}
