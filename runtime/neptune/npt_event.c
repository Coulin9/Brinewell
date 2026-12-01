/*
 * Copyright 2026 Turing Software LLC
 * SPDX-License-Identifier: MIT
 */

#include <assert.h>
#include <inttypes.h>
#include "npt_env.h"
#include "npt_event.h"
#include "npt_com.h"
#include "npt_device.h"
#include "npt_dispatch.h"
#include "npt_renderer.h"
#include "npt_ring.h"
#include "util/os_time.h"
#include "nptunix/npt_unixlib.h"

#if defined(_WIN32)
#include <windows.h>
#else
#include <errno.h>
#include <poll.h>
#include <pthread.h>
#include <unistd.h>
#endif

#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>

struct evtrace_rec {
   uint64_t seq;
   uint64_t token;
   uint64_t ring_idx;
   uint64_t t_seoc_enter;
   uint64_t t_id;
   uint64_t t_reg;
   uint64_t t_armf;
   uint64_t t_subm;
   uint64_t t_queued;
   uint64_t t_seoc_exit;
   uint64_t kicks;
   uint64_t t_pop;
   uint64_t t_ready;
   uint64_t t_set;
   uint64_t t_release;
   uint64_t slices;
   uint64_t direct;
};

#define EVTRACE_RECORDS 262144u

static struct evtrace_rec *evtrace_recs;
static const char *evtrace_prefix;
static int64_t evtrace_qpf;
static atomic_uint evtrace_next;
static atomic_bool evtrace_flushed;
static NPT_TLS bool evtrace_seoc_active;
static NPT_TLS struct evtrace_rec *evtrace_seoc_rec;
static NPT_TLS uint64_t evtrace_seoc_kick0;
static NPT_TLS uint64_t evtrace_seoc_enter;

static uint64_t
evtrace_now(void)
{
#if defined(_WIN32)
   LARGE_INTEGER c;
   QueryPerformanceCounter(&c);
   const uint64_t ticks = (uint64_t)c.QuadPart;
   const uint64_t freq = (uint64_t)evtrace_qpf;
   return (ticks / freq) * 1000000000ull +
          (ticks % freq) * 1000000000ull / freq;
#else
   return 0;
#endif
}

static void npt_event_trace_flush(void);

static void
evtrace_init(void)
{
#if defined(_WIN32)
   const char *prefix = getenv("NPT_EVENT_TRACE");
   if (!prefix || !prefix[0] || evtrace_recs)
      return;
   LARGE_INTEGER f;
   QueryPerformanceFrequency(&f);
   evtrace_qpf = f.QuadPart;
   evtrace_recs = calloc(EVTRACE_RECORDS, sizeof(*evtrace_recs));
   if (!evtrace_recs)
      return;
   evtrace_prefix = prefix;
   atomic_init(&evtrace_next, 0);
   atomic_init(&evtrace_flushed, false);
   atexit(npt_event_trace_flush);
#endif
}

#define EVT_STAMP(rec, field) \
   do { if (rec) (rec)->field = evtrace_now(); } while (0)
#define EVT_SLICE(p) \
   do { if ((p)->trace) (p)->trace->slices++; } while (0)

void
npt_event_trace_seoc_enter(void)
{
#if defined(_WIN32)
   if (!evtrace_recs)
      return;
   evtrace_seoc_enter = evtrace_now();
   evtrace_seoc_kick0 = npt_ring_kick_count;
   evtrace_seoc_active = true;
#endif
}

void
npt_event_trace_arm_begin(void)
{
#if defined(_WIN32)
   evtrace_seoc_rec = NULL;
   if (!evtrace_seoc_active)
      return;
   const uint32_t i = atomic_fetch_add(&evtrace_next, 1);
   if (i >= EVTRACE_RECORDS)
      return;
   struct evtrace_rec *r = &evtrace_recs[i];
   r->seq = i + 1;
   r->t_seoc_enter = evtrace_seoc_enter;
   evtrace_seoc_rec = r;
#endif
}

void
npt_event_trace_seoc_leave(void)
{
#if defined(_WIN32)
   struct evtrace_rec *r = evtrace_seoc_rec;
   if (r) {
      r->t_seoc_exit = evtrace_now();
      r->kicks = npt_ring_kick_count - evtrace_seoc_kick0;
   }
   evtrace_seoc_rec = NULL;
   evtrace_seoc_active = false;
#endif
}

static void
npt_event_trace_flush(void)
{
#if defined(_WIN32)
   if (!evtrace_recs || atomic_exchange(&evtrace_flushed, true))
      return;
   uint32_t n = atomic_load(&evtrace_next);
   if (n > EVTRACE_RECORDS)
      n = EVTRACE_RECORDS;
   char path[MAX_PATH];
   snprintf(path, sizeof(path), "%s-%lu.csv", evtrace_prefix,
            (unsigned long)GetCurrentProcessId());
   FILE *f = fopen(path, "w");
   if (!f)
      return;
   fprintf(f, "seq,token,ring_idx,t_seoc_enter,t_id,t_reg,t_armf,t_subm,"
              "t_queued,t_seoc_exit,kicks,t_pop,t_ready,t_set,t_release,"
              "slices,direct\n");
   for (uint32_t i = 0; i < n; i++) {
      const struct evtrace_rec *r = &evtrace_recs[i];
      fprintf(f, "%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,"
                 "%llu,%llu,%llu,%llu,%llu,%llu\n",
              (unsigned long long)r->seq, (unsigned long long)r->token,
              (unsigned long long)r->ring_idx,
              (unsigned long long)r->t_seoc_enter, (unsigned long long)r->t_id,
              (unsigned long long)r->t_reg, (unsigned long long)r->t_armf,
              (unsigned long long)r->t_subm, (unsigned long long)r->t_queued,
              (unsigned long long)r->t_seoc_exit, (unsigned long long)r->kicks,
              (unsigned long long)r->t_pop, (unsigned long long)r->t_ready,
              (unsigned long long)r->t_set, (unsigned long long)r->t_release,
              (unsigned long long)r->slices, (unsigned long long)r->direct);
   }
   fclose(f);
#endif
}

struct event_pending {
   int    sync_fd;
   struct evtrace_rec *trace;
   void  *handle;
   uint64_t token;     /* single-use host proxy token; released on completion */
   uint32_t ring_idx;  /* event ring the arm occupies until completion */
   bool   direct;      /* KMD signals `handle` itself from its completion
                        * DPC; the waiter only releases the token */
   struct event_pending *next;
   /* NPT_EVENT_WAITER_TRACE: push_us == 0 means tracing was off at
    * enqueue.  pop_us keeps the FIRST pop so round-robin re-queues
    * still measure head-of-line time, not the last hop. */
   int64_t  push_us;
   int64_t  pop_us;
   uint32_t pop_depth; /* entries still queued at first pop */
};

static int64_t
event_now_us(void)
{
   return os_time_get_nano() / 1000;
}

/* Upper bound on waiter threads.  Sized for the concurrent presents a
 * compositor drives through one device; past it arms queue rather than
 * spawn, since each extra thread only pays off while an arm is outstanding. */
#define NPT_EVENT_WAITER_MAX 8

/* Wait-slice granularity: bounds both shutdown latency at join and how
 * long a slow arm holds its pool thread before yielding to queued work. */
#define NPT_EVENT_WAIT_SLICE_MS 2000
#define NPT_QUEUE_ARM_BUCKETS 256

struct npt_event_state {
   /* Half-open [base, end) carving the upper portion of the host's
    * sync_queues table; sized from the renderer's
    * max_timeline_count so we don't collide with Present rings.
    * See npt_renderer_event_ring_base in npt_renderer.h. */
   uint32_t                       ring_base;
   uint32_t                       ring_end;
   _Atomic uint32_t               next_event_ring_idx;
   /* App-event arms outstanding per event ring (index - ring_base).
    * Each host ring retires its fences in order, and an app may arm an
    * event for a value that is reached much later, so every later fence
    * on that ring waits behind it.  Arms go to the least-occupied ring;
    * present and gate arms are short and are not counted. */
   _Atomic uint32_t               app_arms[NPT_MAX_TIMELINES];

   /* Holds ARM + submit_present_fence back-to-back on the same ring. */
   mtx_t                          arm_mutex;

   /* Dedicated transport ring for the synchronous GATE_WAIT arms
    * (D3D12 DDI).  On the method ring the arm's reply queues behind
    * the recording flood and the host's ExecuteCommandLists, costing
    * milliseconds per arm on the submit thread; on this otherwise-empty
    * ring it is a bare wire round trip.  Safe because GATE_WAIT has no
    * FIFO dependency on
    * any other ring's traffic: it references only the long-created
    * drain fence object, and fence-vs-arm arrival order is already
    * handled by the host's pending-arm/parked-fence pairing.
    * Lazily created under arm_mutex; NULL until first gate arm. */
   struct npt_ring               *gate_ring;

   /* Arms waiting for a waiter thread, oldest first.  Each entry occupies a
    * waiter for as long as its fence takes to retire, so the queue is FIFO
    * and serviced by a pool: one thread would make every arm wait out the
    * one ahead of it, and the present gate arms once per frame per
    * swapchain, with several swapchains presenting concurrently. */
   mtx_t                          pending_mutex;
   cnd_t                          pending_cond;
   struct event_pending         *pending_head;
   struct event_pending         *pending_tail;
   uint32_t                       pending_count;
   _Atomic bool                   waiter_join;
   /* Threads alive, and of those the ones blocked in cnd_wait with no entry.
    * Both under pending_mutex; waiter_count is also the used length of
    * waiter_thread. */
   uint32_t                       waiter_count;
   uint32_t                       waiter_idle;
#if defined(_WIN32)
   HANDLE                         waiter_thread[NPT_EVENT_WAITER_MAX];
#else
   pthread_t                      waiter_thread[NPT_EVENT_WAITER_MAX];
#endif

   bool                           queue_mode;
   mtx_t                          queue_mutex;
   struct event_queue_arm        *queue_arm_buckets[NPT_QUEUE_ARM_BUCKETS];
   _Atomic uint32_t               budget_cookie_next;
   struct event_budget_reg       *budget_regs;
   _Atomic bool                   dispatch_join;
   bool                           dispatch_started;
#if defined(_WIN32)
   HANDLE                         dispatch_thread;
#else
   pthread_t                      dispatch_thread;
#endif
};

struct event_budget_reg {
   uint32_t cookie;
   void    *handle;
   struct event_budget_reg *next;
};

struct event_queue_arm {
   uint64_t token;
   void    *handle;
   uint32_t ring_idx;
   struct event_queue_arm *next;
};

static struct event_queue_arm *
queue_arm_take(struct npt_event_state *st, uint64_t token)
{
   struct event_queue_arm **pp =
      &st->queue_arm_buckets[token & (NPT_QUEUE_ARM_BUCKETS - 1)];
   while (*pp) {
      if ((*pp)->token == token) {
         struct event_queue_arm *a = *pp;
         *pp = a->next;
         return a;
      }
      pp = &(*pp)->next;
   }
   return NULL;
}

static bool
queue_arm_remove(struct npt_event_state *st, struct event_queue_arm *a)
{
   struct event_queue_arm **pp =
      &st->queue_arm_buckets[a->token & (NPT_QUEUE_ARM_BUCKETS - 1)];
   while (*pp) {
      if (*pp == a) {
         *pp = a->next;
         return true;
      }
      pp = &(*pp)->next;
   }
   return false;
}

/* Pick an event ring: the first with no outstanding app arm, starting
 * from a rotating position, else the least occupied. */
static uint32_t
event_pick_ring(struct npt_event_state *st)
{
   const uint32_t span = st->ring_end - st->ring_base;
   const uint32_t start = atomic_fetch_add(&st->next_event_ring_idx, 1) % span;
   uint32_t best = start;
   uint32_t best_load = UINT32_MAX;
   for (uint32_t i = 0; i < span; i++) {
      const uint32_t r = (start + i) % span;
      const uint32_t load = atomic_load(&st->app_arms[r]);
      if (load < best_load) {
         best = r;
         best_load = load;
         if (!load)
            break;
      }
   }
   return st->ring_base + best;
}

#if defined(__WINE__)
static void
do_set_event(void *handle)
{
   if (handle)
      SetEvent((HANDLE)handle);
}
/* PE has no poll(); route through the unixlib. */
static int
wait_one(int fd, int timeout_ms)
{
   if (npt_unixlib_ensure_init() != 0)
      return -1;
   struct npt_unix_wait_fd_params p = {
      .fd = fd, .timeout_ms = timeout_ms, .result = -1,
   };
   if (npt_wine_unix_call(npt_unix_wait_fd, &p) != 0)
      return -1;
   return p.result;
}
static void
close_fd(int fd)
{
   if (fd < 0 || npt_unixlib_ensure_init() != 0)
      return;
   struct npt_unix_close_params p = { .fd = fd };
   npt_wine_unix_call(npt_unix_close, &p);
}
#elif defined(_WIN32)
static void
do_set_event(void *handle)
{
   if (handle)
      SetEvent((HANDLE)handle);
}
static int
wait_one(int fd, int timeout_ms)
{
   /* fd carries a Win32 auto-reset event HANDLE from
    * npt_vgw32_submit_present_fence; the KMD signals it from its completion DPC
    * when the host retires the event-ring fence, i.e. at GPU completion. */
   HANDLE h = (HANDLE)(ULONG_PTR)(ULONG)fd;
   DWORD rc = WaitForSingleObject(h, (DWORD)timeout_ms);
   return rc == WAIT_OBJECT_0 ? 1 : (rc == WAIT_TIMEOUT ? 0 : -1);
}
static void
close_fd(int fd)
{
   if (fd >= 0)
      CloseHandle((HANDLE)(ULONG_PTR)(ULONG)fd);
}
#else
static void
do_set_event(void *handle)
{
   (void)handle;
}
static int
wait_one(int fd, int timeout_ms)
{
   struct pollfd pfd = { .fd = fd, .events = POLLIN, .revents = 0 };
   int ret;
   do { ret = poll(&pfd, 1, timeout_ms); } while (ret < 0 && errno == EINTR);
   return ret;
}
static void
close_fd(int fd)
{
   if (fd >= 0) close(fd);
}
#endif

#if defined(__WINE__)
#define NPT_EVENT_DISPATCH_SLICE_NS (500ull * 1000ull * 1000ull)

#if defined(_WIN32)
static DWORD WINAPI event_dispatch_thread(LPVOID arg)
#else
static void *event_dispatch_thread(void *arg)
#endif
{
   struct npt_device *dev = arg;
   struct npt_event_state *st = dev->event;
   struct npt_context_status_page *page = dev->renderer->status;
   uint64_t head =
      atomic_load_explicit(&page->evt_head, memory_order_acquire);

   for (;;) {
      const uint64_t tail =
         atomic_load_explicit(&page->evt_tail, memory_order_acquire);
      while (head < tail) {
         const uint64_t tok = atomic_load_explicit(
            &page->evt_tokens[head % NPT_COMPLETION_QUEUE_SIZE],
            memory_order_relaxed);
         if (tok == NPT_EVENT_TOKEN_BUDGET_CHANGE) {
            mtx_lock(&st->queue_mutex);
            for (struct event_budget_reg *r = st->budget_regs; r; r = r->next)
               do_set_event(r->handle);
            mtx_unlock(&st->queue_mutex);
            npt_device_trim_memory(dev);
            head++;
            continue;
         }
         void *handle = NULL;
         uint32_t ring_idx = 0;
         bool found = false;
         mtx_lock(&st->queue_mutex);
         struct event_queue_arm *a = queue_arm_take(st, tok);
         if (a) {
            handle = a->handle;
            ring_idx = a->ring_idx;
            found = true;
            free(a);
         }
         mtx_unlock(&st->queue_mutex);
         if (found) {
            atomic_fetch_sub(&st->app_arms[ring_idx - st->ring_base], 1);
            do_set_event(handle);
         }
         head++;
      }
      atomic_store_explicit(&page->evt_head, head, memory_order_release);
      if (atomic_load(&st->dispatch_join) ||
          atomic_load_explicit(&page->lost, memory_order_acquire))
         break;
      npt_renderer_counter_wait(
         dev->renderer,
         offsetof(struct npt_context_status_page, evt_tail),
         offsetof(struct npt_context_status_page, guest_waiters),
         offsetof(struct npt_context_status_page, lost),
         head + 1, (int64_t)NPT_EVENT_DISPATCH_SLICE_NS);
   }

   if (!atomic_load(&st->dispatch_join)) {
      mtx_lock(&st->queue_mutex);
      struct event_queue_arm *a = NULL;
      for (unsigned i = 0; i < NPT_QUEUE_ARM_BUCKETS; i++) {
         struct event_queue_arm *n = st->queue_arm_buckets[i];
         while (n) {
            struct event_queue_arm *next = n->next;
            n->next = a;
            a = n;
            n = next;
         }
         st->queue_arm_buckets[i] = NULL;
      }
      mtx_unlock(&st->queue_mutex);
      while (a) {
         struct event_queue_arm *next = a->next;
         atomic_fetch_sub(&st->app_arms[a->ring_idx - st->ring_base], 1);
         do_set_event(a->handle);
         free(a);
         a = next;
      }
   }
#if defined(_WIN32)
   return 0;
#else
   return NULL;
#endif
}
#endif

#if defined(_WIN32) || defined(__WINE__)
/* See npt_event.h.  Deliberately never closed: a late-firing arm from a
 * previous wait must SetEvent a handle we still own -- CloseHandle
 * followed by kernel handle-value reuse would signal a stranger's
 * object.  One event per thread that ever blocks is a bounded leak. */
void *
npt_event_thread_temp_event(void)
{
   static NPT_TLS HANDLE tls_ev;
   if (!tls_ev)
      tls_ev = CreateEventW(NULL, FALSE /* auto-reset */, FALSE, NULL);
   return (void *)tls_ev;
}

/* Value-poll cadence for the blocking wait.  The armed wake is the fast
 * path (the host publishes the value before it signals); the slice only
 * bounds the cost of a lost wake or a failed arm. */
#define NPT_BLOCK_SLICE_MS 20
/* Slices between authoritative cross-checks, and between stall reports. */
#define NPT_BLOCK_SYNC_SLICES 50
#define NPT_BLOCK_STALL_SLICES 500

void
npt_event_block_until_value(struct npt_device *dev,
                            const struct npt_event_block_ops *ops,
                            void *self, uint64_t value)
{
   HANDLE ev = (HANDLE)npt_event_thread_temp_event();
   uint64_t token = 0;
   if (ev) {
      /* Drain a stale wake left by a previous wait on this thread whose
       * arm fired after that wait had already exited on the value. */
      WaitForSingleObject(ev, 0);
      token = npt_event_arm(dev, (void *)ev);
      if (token)
         ops->arm(self, value, token);
   }

   uint32_t slices = 0;
   while (!ops->reached(self, value) && !npt_device_lost(dev)) {
      if (ev)
         WaitForSingleObject(ev, NPT_BLOCK_SLICE_MS);
      else
         npt_relax_sleep_us(1000);
      slices++;
      if (slices % NPT_BLOCK_SYNC_SLICES == 0 &&
          ops->reached_sync(self, value))
         return;
      if (slices % NPT_BLOCK_STALL_SLICES == 0) {
         npt_log("%s fence: SetEventOnCompletion(%" PRIu64 ", NULL) still "
                 "waiting after ~%us (armed=%d)", ops->name, value,
                 slices * NPT_BLOCK_SLICE_MS / 1000u, token != 0);
      }
   }
}
#endif

#if defined(_WIN32)
static DWORD WINAPI event_waiter_thread(LPVOID arg)
#else
static void *event_waiter_thread(void *arg)
#endif
{
   struct npt_device *dev = arg;
   struct npt_event_state *st = dev->event;

   for (;;) {
      mtx_lock(&st->pending_mutex);
      st->waiter_idle++;
      while (!st->pending_head && !atomic_load(&st->waiter_join))
         cnd_wait(&st->pending_cond, &st->pending_mutex);
      st->waiter_idle--;
      if (atomic_load(&st->waiter_join) && !st->pending_head) {
         mtx_unlock(&st->pending_mutex);
         break;
      }
      struct event_pending *p = st->pending_head;
      st->pending_head = p->next;
      if (!st->pending_head)
         st->pending_tail = NULL;
      st->pending_count--;
      if (p->push_us && !p->pop_us) {
         p->pop_us = event_now_us();
         p->pop_depth = st->pending_count;
      }
      EVT_STAMP(p->trace, t_pop);
      mtx_unlock(&st->pending_mutex);

      /* Wait a slice at a time (each slice caps shutdown latency at
       * join).  An arm is never dropped on timeout -- a fence that
       * takes longer than one slice, or whose host-side signal is
       * delayed, would otherwise silently lose the SetEvent and hang
       * the app on its Win32 event.  But a slow arm must not
       * monopolize its pool thread while other arms are queued (the
       * pool is small and D3D12 apps leave many events armed for
       * later values): on timeout, if other work is waiting, re-queue
       * this arm to the tail and service the next, so the pool
       * round-robins instead of starving.  Only when this arm is the
       * sole outstanding one does the thread wait it out in place. */
      EVT_SLICE(p);
      int rc = wait_one(p->sync_fd, NPT_EVENT_WAIT_SLICE_MS);
      while (rc == 0 && !atomic_load(&st->waiter_join)) {
         mtx_lock(&st->pending_mutex);
         bool others_waiting = st->pending_head != NULL;
         if (others_waiting) {
            p->next = NULL;
            if (st->pending_tail)
               st->pending_tail->next = p;
            else
               st->pending_head = p;
            st->pending_tail = p;
            st->pending_count++;
            /* Wake an idle peer so the re-queued arm keeps a servicer. */
            cnd_signal(&st->pending_cond);
            mtx_unlock(&st->pending_mutex);
            p = NULL;
            break;
         }
         mtx_unlock(&st->pending_mutex);
         EVT_SLICE(p);
         rc = wait_one(p->sync_fd, NPT_EVENT_WAIT_SLICE_MS);
      }
      if (!p)
         continue; /* re-queued for a round-robin turn */

      if (rc > 0) {
         EVT_STAMP(p->trace, t_ready);
         /* When the KMD signalled the app event directly from its DPC
          * this thread's only job left is the token release. */
         if (!p->direct)
            do_set_event(p->handle);
         EVT_STAMP(p->trace, t_set);
      } else if (rc == 0) {
         /* Device teardown with the fence still pending.  The event may
          * be the app's own, and signalling it would claim a completion
          * that never happened. */
         npt_log("event: dropping arm for handle %p at shutdown", p->handle);
      } else {
         /* The wait itself failed, so this arm can never complete.  A
          * lost SetEvent parks the app on its event forever, which is
          * worse than an early one; signal and log loudly. */
         npt_log("event: wait failed for handle %p (rc=%d) -- signaling "
                 "anyway", p->handle, rc);
         do_set_event(p->handle);
      }
      if (p->push_us) {
         /* queued_us is time spent waiting for a pool thread (head-of-
          * line pressure); wait_us is the fence itself.  A large
          * queued_us localises the latency to this pool, not the host. */
         const int64_t done_us = event_now_us();
         if (done_us - p->push_us >=
             (int64_t)npt_env.event_waiter_trace_ms * 1000)
            npt_log("event-waiter SLOW queued_us=%" PRId64
                    " wait_us=%" PRId64 " depth=%u handle=%p",
                    p->pop_us - p->push_us, done_us - p->pop_us,
                    p->pop_depth, p->handle);
      }
      close_fd(p->sync_fd);
      atomic_fetch_sub(&st->app_arms[p->ring_idx - st->ring_base], 1);
      /* Single-use proxy: release after completion (the host firing
       * necessarily preceded the KMD signal we just consumed). */
      npt_dispatch_event_release_ring(npt_device_method_ring(dev), p->token);
      EVT_STAMP(p->trace, t_release);
      free(p);
   }
#if defined(_WIN32)
   return 0;
#else
   return NULL;
#endif
}

/* Add one thread to the pool.  Caller holds pending_mutex except at init,
 * where no other thread can see the state yet. */
static void
event_waiter_spawn(struct npt_device *dev, struct npt_event_state *st)
{
   if (st->waiter_count >= NPT_EVENT_WAITER_MAX)
      return;
#if defined(_WIN32)
   HANDLE t = CreateThread(NULL, 0, event_waiter_thread, dev, 0, NULL);
   if (!t)
      return;
   st->waiter_thread[st->waiter_count++] = t;
#else
   if (pthread_create(&st->waiter_thread[st->waiter_count], NULL,
                      event_waiter_thread, dev) != 0)
      return;
   st->waiter_count++;
#endif
}

void
npt_event_init(struct npt_device *dev)
{
   /* The trace reads npt_env directly from arm/waiter paths; init here
    * so a process that reaches them first doesn't read a zeroed env. */
   npt_env_init();
   evtrace_init();

   struct npt_event_state *st = calloc(1, sizeof(*st));
   if (!st) return;

   mtx_init(&st->arm_mutex, mtx_plain);
   mtx_init(&st->pending_mutex, mtx_plain);
   cnd_init(&st->pending_cond);
   mtx_init(&st->queue_mutex, mtx_plain);
   atomic_init(&st->budget_cookie_next, 1);
   st->budget_regs = NULL;
   atomic_init(&st->dispatch_join, false);
#if defined(__WINE__)
   if (dev->renderer->status &&
       dev->renderer->status->version == NPT_CONTEXT_STATUS_VERSION &&
       dev->renderer->ops.counter_wait) {
      const int pr = npt_renderer_counter_wait(
         dev->renderer,
         offsetof(struct npt_context_status_page, evt_tail),
         offsetof(struct npt_context_status_page, guest_waiters),
         offsetof(struct npt_context_status_page, lost),
         0, 0);
      st->queue_mode = pr != -NPT_COUNTER_WAIT_ENOTTY &&
                       pr != -NPT_COUNTER_WAIT_EINVAL;
      if (!st->queue_mode)
         npt_log("event: counter-wait ioctl unsupported (rc=%d), "
                 "using waiter pool", pr);
   }
#endif
   const struct npt_renderer_info *info = &dev->renderer->info;
   st->ring_base = npt_renderer_event_ring_base(info);
   st->ring_end  = npt_renderer_event_ring_end(info);
   assert(st->ring_end > st->ring_base);
   atomic_init(&st->next_event_ring_idx, 0);
   atomic_init(&st->waiter_join, false);
   st->pending_head = NULL;

   /* Set dev->event before thread create so the waiter can read it. */
   dev->event = st;

   event_waiter_spawn(dev, st);
}

void
npt_event_fini(struct npt_device *dev)
{
   struct npt_event_state *st = dev->event;
   if (!st) return;

   /* Wake every waiter so they observe the flag immediately.  The count is
    * stable here: only npt_event_arm grows the pool, and the device is being
    * destroyed. */
   mtx_lock(&st->pending_mutex);
   atomic_store(&st->waiter_join, true);
   cnd_broadcast(&st->pending_cond);
   const uint32_t waiters = st->waiter_count;
   mtx_unlock(&st->pending_mutex);

   for (uint32_t i = 0; i < waiters; i++) {
#if defined(_WIN32)
      WaitForSingleObject(st->waiter_thread[i], INFINITE);
      CloseHandle(st->waiter_thread[i]);
#else
      pthread_join(st->waiter_thread[i], NULL);
#endif
   }

#if defined(__WINE__)
   if (st->queue_mode) {
      atomic_store(&st->dispatch_join, true);
      /* Kick the dispatcher out of a COUNTER_WAIT slice so it observes
       * dispatch_join now instead of up to 500 ms later.  Best-effort:
       * if the submit fails, the slice still bounds the join. */
      npt_dispatch_event_queue_kick(npt_device_method_ring(dev));
      if (st->dispatch_started) {
#if defined(_WIN32)
         WaitForSingleObject(st->dispatch_thread, INFINITE);
         CloseHandle(st->dispatch_thread);
#else
         pthread_join(st->dispatch_thread, NULL);
#endif
      }
      for (unsigned i = 0; i < NPT_QUEUE_ARM_BUCKETS; i++) {
         while (st->queue_arm_buckets[i]) {
            struct event_queue_arm *a = st->queue_arm_buckets[i];
            st->queue_arm_buckets[i] = a->next;
            free(a);
         }
      }
   }
#endif

   while (st->budget_regs) {
      struct event_budget_reg *r = st->budget_regs;
      st->budget_regs = r->next;
#if defined(_WIN32)
      if (r->handle)
         CloseHandle((HANDLE)r->handle);
#endif
      free(r);
   }

   while (st->pending_head) {
      struct event_pending *p = st->pending_head;
      st->pending_head = p->next;
      close_fd(p->sync_fd);
      free(p);
   }
   st->pending_tail  = NULL;
   st->pending_count = 0;

   if (st->gate_ring) {
      mtx_lock(&dev->instance_rings_mutex);
      list_del(&st->gate_ring->instance_head);
      mtx_unlock(&dev->instance_rings_mutex);
      npt_ring_destroy(st->gate_ring);
      st->gate_ring = NULL;
   }

   cnd_destroy(&st->pending_cond);
   mtx_destroy(&st->pending_mutex);
   mtx_destroy(&st->queue_mutex);
   mtx_destroy(&st->arm_mutex);
   free(st);
   dev->event = NULL;
}

static uint64_t
event_arm_abort(struct npt_device *dev, struct npt_event_state *st,
                uint32_t ring_idx, uint64_t token)
{
   atomic_fetch_sub(&st->app_arms[ring_idx - st->ring_base], 1);
   npt_dispatch_event_release_ring(npt_device_method_ring(dev), token);
   return 0;
}

#if defined(__WINE__)
/* Caller holds st->arm_mutex. */
static void
event_ensure_dispatch_started_locked(struct npt_device *dev,
                                     struct npt_event_state *st)
{
   if (st->dispatch_started)
      return;
#if defined(_WIN32)
   HANDLE t = CreateThread(NULL, 0,
                           (LPTHREAD_START_ROUTINE)event_dispatch_thread,
                           dev, 0, NULL);
   if (t) {
      st->dispatch_thread = t;
      st->dispatch_started = true;
   }
#else
   if (pthread_create(&st->dispatch_thread, NULL,
                      event_dispatch_thread, dev) == 0)
      st->dispatch_started = true;
#endif
}
#endif

void
npt_event_budget_register(struct npt_device *dev, void *hEvent,
                          uint32_t *out_cookie)
{
   if (!out_cookie)
      return;
   *out_cookie = 0;
   if (!dev || !dev->event || !hEvent)
      return;

   struct npt_event_state *st = dev->event;
   uint32_t cookie;
   do {
      cookie = atomic_fetch_add(&st->budget_cookie_next, 1);
   } while (cookie == 0);
   *out_cookie = cookie;

   void *stored = NULL;
#if defined(_WIN32)
   HANDLE dup = NULL;
   if (DuplicateHandle(GetCurrentProcess(), (HANDLE)hEvent,
                       GetCurrentProcess(), &dup,
                       EVENT_MODIFY_STATE, FALSE, 0))
      stored = (void *)dup;
#else
   stored = hEvent;
#endif
   if (!stored)
      return;

   struct event_budget_reg *reg = malloc(sizeof(*reg));
   if (!reg) {
#if defined(_WIN32)
      CloseHandle((HANDLE)stored);
#endif
      return;
   }
   reg->cookie = cookie;
   reg->handle = stored;

   mtx_lock(&st->queue_mutex);
   reg->next = st->budget_regs;
   st->budget_regs = reg;
   mtx_unlock(&st->queue_mutex);

#if defined(__WINE__)
   if (st->queue_mode) {
      mtx_lock(&st->arm_mutex);
      event_ensure_dispatch_started_locked(dev, st);
      mtx_unlock(&st->arm_mutex);
   }
#endif
}

void
npt_event_budget_unregister(struct npt_device *dev, uint32_t cookie)
{
   if (!dev || !dev->event || !cookie)
      return;
   struct npt_event_state *st = dev->event;
   struct event_budget_reg *removed = NULL;

   mtx_lock(&st->queue_mutex);
   struct event_budget_reg **pp = &st->budget_regs;
   while (*pp) {
      if ((*pp)->cookie == cookie) {
         removed = *pp;
         *pp = removed->next;
         break;
      }
      pp = &(*pp)->next;
   }
   mtx_unlock(&st->queue_mutex);

   if (removed) {
#if defined(_WIN32)
      if (removed->handle)
         CloseHandle((HANDLE)removed->handle);
#endif
      free(removed);
   }
}

uint64_t
npt_event_arm(struct npt_device *dev, void *hEvent)
{
   if (!dev || !hEvent || !dev->event)
      return 0;
   if (npt_device_lost(dev)) {
      SetEvent((HANDLE)hEvent);
      return 0;
   }

   struct npt_event_state *st = dev->event;

   /* SINGLE-USE token, minted per arm.  Keying the host proxy by the
    * raw HANDLE value reused one proxy pipe across every wait on the
    * same Win32 event -- and, as npt_event_arm_token_fd documents,
    * "the host eventfd proxy is never drained, so a signaled proxy
    * can't be re-armed for a second wait": after the first firing,
    * every later wait on that event completed instantly.  Apps reuse
    * one event across frames for fence pacing, so every such wait
    * observed the PREVIOUS operation's completion.  A fresh token
    * per arm gives each wait its own proxy; the waiter releases it
    * after the KMD-signalled completion, which the host firing
    * necessarily precedes. */
   npt_event_trace_arm_begin();
   struct evtrace_rec *trc = evtrace_seoc_rec;
   uint64_t token = npt_com_allocate_next_id();
   EVT_STAMP(trc, t_id);
   if (trc)
      trc->token = token;
   npt_dispatch_event_register_ring(npt_device_method_ring(dev), token);
   EVT_STAMP(trc, t_reg);

   const uint32_t ring_idx = event_pick_ring(st);
   atomic_fetch_add(&st->app_arms[ring_idx - st->ring_base], 1);

#if defined(__WINE__)
   if (st->queue_mode) {
      struct event_queue_arm *a = calloc(1, sizeof(*a));
      if (!a)
         return event_arm_abort(dev, st, ring_idx, token);
      a->token = token;
      a->handle = hEvent;
      a->ring_idx = ring_idx;

      mtx_lock(&st->arm_mutex);
      mtx_lock(&st->queue_mutex);
      const unsigned b = token & (NPT_QUEUE_ARM_BUCKETS - 1);
      a->next = st->queue_arm_buckets[b];
      st->queue_arm_buckets[b] = a;
      mtx_unlock(&st->queue_mutex);
      bool arm_ok = npt_dispatch_event_arm_queue(npt_device_method_ring(dev),
                                                 token, ring_idx);
      if (arm_ok)
         event_ensure_dispatch_started_locked(dev, st);
      arm_ok = arm_ok && st->dispatch_started;
      mtx_unlock(&st->arm_mutex);
      if (!arm_ok) {
         mtx_lock(&st->queue_mutex);
         queue_arm_remove(st, a);
         mtx_unlock(&st->queue_mutex);
         free(a);
         return event_arm_abort(dev, st, ring_idx, token);
      }
      if (atomic_load_explicit(&dev->renderer->status->lost,
                               memory_order_acquire)) {
         mtx_lock(&st->queue_mutex);
         const bool removed = queue_arm_remove(st, a);
         mtx_unlock(&st->queue_mutex);
         if (removed) {
            atomic_fetch_sub(&st->app_arms[ring_idx - st->ring_base], 1);
            do_set_event(a->handle);
            free(a);
         }
         return token;
      }
      EVT_STAMP(trc, t_armf);
      if (trc)
         trc->ring_idx = ring_idx;
      return token;
   }
#endif

   /* Same dispatch thread as the SetEventOnCompletion that follows
    * and the DC::Signal that triggers the fence.  Pre-DC fallback
    * to primary is safe (nothing's racing yet). */
   mtx_lock(&st->arm_mutex);
   bool arm_ok = npt_dispatch_event_arm_fence(npt_device_method_ring(dev),
                                              token, ring_idx);
   EVT_STAMP(trc, t_armf);
   if (!arm_ok) {
      mtx_unlock(&st->arm_mutex);
      return event_arm_abort(dev, st, ring_idx, token);
   }
   /* Hand the app's own event to the transport so the KMD can
    * KeSetEvent it straight from the completion DPC; the waiter then
    * only does token bookkeeping for that arm. */
   bool direct_ok = false;
   int sync_fd = npt_renderer_submit_present_fence_direct(dev->renderer,
                                                          ring_idx, hEvent,
                                                          &direct_ok);
   EVT_STAMP(trc, t_subm);
   mtx_unlock(&st->arm_mutex);

   if (sync_fd < 0)
      return event_arm_abort(dev, st, ring_idx, token);

   struct event_pending *p = calloc(1, sizeof(*p));
   if (!p) {
      close_fd(sync_fd);
      return event_arm_abort(dev, st, ring_idx, token);
   }
   p->sync_fd = sync_fd;
   p->handle  = hEvent;
   p->token   = token;
   p->ring_idx = ring_idx;
   p->direct  = direct_ok;
   p->trace   = trc;
   if (trc) {
      trc->ring_idx = ring_idx;
      trc->direct = direct_ok;
   }
   if (npt_env.event_waiter_trace_ms)
      p->push_us = event_now_us();

   mtx_lock(&st->pending_mutex);
   p->next = NULL;
   if (st->pending_tail)
      st->pending_tail->next = p;
   else
      st->pending_head = p;
   st->pending_tail = p;
   st->pending_count++;
   /* Grow the pool when the queue outruns the waiters still unclaimed: an
    * idle waiter that has been signalled but not yet woken is still counted
    * idle, so comparing against the depth avoids piling a second arm onto it.
    * Each arm gates a present and holds its waiter until the fence retires. */
   if (st->pending_count > st->waiter_idle)
      event_waiter_spawn(dev, st);
   cnd_signal(&st->pending_cond);
   EVT_STAMP(trc, t_queued);
   mtx_unlock(&st->pending_mutex);
   return token;
}

/*
 * Single-use token arm for callers that consume the sync_file
 * themselves (the guest swapchain's per-Present GPU-done fence)
 * instead of routing through the waiter thread.  Shares the ring
 * allocator and arm_mutex with npt_event_arm so ARM +
 * submit_present_fence pairs from both users can never cross-match on
 * a ring's host-side FIFO.
 *
 * The caller owns the returned fd (or -1) and must pair a successful
 * arm with npt_event_release_token once the wait is over -- tokens
 * are single-use: the host eventfd proxy is never drained, so a
 * signaled proxy can't be re-armed for a second wait.
 */
int
npt_event_arm_token_fd(struct npt_device *dev, uint64_t token)
{
   struct npt_event_state *st = dev->event;
   if (!st || !token)
      return -1;

   npt_dispatch_event_register_ring(npt_device_method_ring(dev), token);

   const uint32_t ring_idx = event_pick_ring(st);

   mtx_lock(&st->arm_mutex);
   bool arm_ok = npt_dispatch_event_arm_fence(npt_device_method_ring(dev),
                                              token, ring_idx);
   int sync_fd = arm_ok
      ? npt_renderer_submit_present_fence(dev->renderer, ring_idx) : -1;
   mtx_unlock(&st->arm_mutex);

   if (sync_fd < 0)
      npt_dispatch_event_release_ring(npt_device_method_ring(dev), token);
   return sync_fd;
}

void
npt_event_release_token(struct npt_device *dev, uint64_t token)
{
   if (token)
      npt_dispatch_event_release_ring(npt_device_method_ring(dev), token);
}

/*
 * Monitored-fence gate arm (D3D12 DDI): pair a host event-ring fence
 * with a KMD gate token.  The KMD's VIOGPU_ARM_GATE escape submits the
 * empty fenced SUBMIT_3D and fires the returned token when the host
 * retires the fence at real GPU completion; a DMA packet on the D3D12
 * queue's kernel context (VIOGPU_CMD_GATE{token}) parks on it, which is
 * what gates dxgkrnl's monitored-fence packets.
 *
 * The host side is a GATE_WAIT: SetEventOnCompletion(drain fence, value)
 * onto the ring's PERSISTENT gate eventfd, with value-checked
 * retirement (GetCompletedValue >= value re-verified on every wakeup).
 * Per-arm single-use eventfds were unsound: the host D3D library fires
 * callbacks asynchronously by NUMERIC fd, and fd reuse after retirement
 * lets a late fire signal the NEXT gate, which reads back stale by one.
 *
 * Returns the KMD gate token (0 on failure).
 */
/* Transport ring for GATE_WAIT (see gate_ring in npt_event_state).
 * Called under arm_mutex.  Falls back to the method ring if creation
 * fails. */
static struct npt_ring *
event_gate_transport_ring(struct npt_device *dev, struct npt_event_state *st)
{
   if (st->gate_ring)
      return st->gate_ring;
   struct npt_ring_layout layout;
   npt_ring_get_layout(16u * 1024u, sizeof(uint32_t), &layout);
   const uint64_t ring_id = atomic_fetch_add(&dev->next_ring_id, 1);
   struct npt_ring *ring =
      npt_ring_create(dev, &layout, ring_id, false /* is_tls_ring */);
   if (!ring)
      return npt_device_method_ring(dev);
   mtx_lock(&dev->instance_rings_mutex);
   list_addtail(&ring->instance_head, &dev->instance_rings);
   mtx_unlock(&dev->instance_rings_mutex);
   st->gate_ring = ring;
   return ring;
}

uint64_t
npt_event_gate_arm(struct npt_device *dev, uint64_t fence_obj_id,
                   uint64_t value)
{
   if (!dev || !dev->event)
      return 0;
   struct npt_event_state *st = dev->event;

   const uint32_t ring_idx = event_pick_ring(st);

   mtx_lock(&st->arm_mutex);
   /* Escape first: if the fence outruns the GATE_WAIT the host parks it
    * (the pairing handles either order).  The reverse order with a
    * failing escape would leave an orphaned pending-arm that mispairs
    * with this ring's next fence. */
   uint64_t kmd_token = npt_renderer_arm_gate_fence(dev->renderer, ring_idx);
   bool arm_ok = kmd_token != 0 &&
      npt_dispatch_event_gate_wait(event_gate_transport_ring(dev, st),
                                   fence_obj_id, value, ring_idx);
   mtx_unlock(&st->arm_mutex);

   if (!kmd_token)
      return 0;
   if (!arm_ok) {
      /* The KMD fence is in flight with no arm: it parks host-side and
       * would pair off-by-one with this ring's next arm.  A GATE_WAIT
       * failure means the method ring is already fatal; log loud and
       * let the caller skip the gate (TDR recovery applies if the ring
       * truly died). */
      npt_log("event: GATE_WAIT failed after escape (ring=%u) -- "
              "ring fatal?", ring_idx);
      return 0;
   }
   return kmd_token;
}
