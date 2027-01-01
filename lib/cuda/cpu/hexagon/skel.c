/* The DSP's side of NFCXX_CUDA_TARGET=hexagon (docs/notes/cuda-cpu.md): device memory, the kernels of the program's modules and
 * their launches, behind the tg_graph interface that the Hexagon worker of tools/onnx-remote-workers speaks. The host's runtime
 * (lib/cuda/cpu/runtime.cpp) links this file with the modules (the C of tools/pathb-c-emit) into a program, and sends it commands.
 *
 * One run() takes a list of commands in `input` and gives their answers in `output`, both of a fixed size (NFC_IO_BYTES):
 *   input:  u32 magic, u32 count, then per command: u32 op, u32 bytes of what follows (a multiple of 8), the operands
 *   output: u32 magic, u32 count, then per command: u32 status, u32 bytes of what follows (a multiple of 8), the answer
 * A command that fails ends the list. Device memory is the DSP's heap; an address is 32 bits.
 *
 * The threads of a block are fibers on a worker's stack, below what the worker itself uses: QuRT traps a frame that is made below
 * the limit of the thread's stack, so the fibers' stacks have to be inside it. */
#include <stdlib.h>
#include <string.h>
#include "qurt.h"
#include "AEEStdErr.h"
#include "HAP_power.h"
#include "HAP_compute_res.h"
#include "tg_graph.h"
#include "kernel_rt.h"
#include "hexagon_protocol.h"
extern unsigned long long HAP_perf_get_time_us(void);

/* The modules: each has a pointer to its table in this section. Hidden, as everything here but the skel's entry: the DSP's loader
 * gives a program the symbols of the programs loaded before it. */
extern const nfc_module *const __start_nfc_modules[] __attribute__((visibility("hidden")));
extern const nfc_module *const __stop_nfc_modules[] __attribute__((visibility("hidden")));
static u32 modules(void) { return (u32)(__stop_nfc_modules - __start_nfc_modules); }
/* The kernels written by hand (NFC_NATIVES): a list for each file of them, if the program has any. */
extern const nfc_native *const __start_nfc_native_lists[] __attribute__((visibility("hidden"), weak));
extern const nfc_native *const __stop_nfc_native_lists[] __attribute__((visibility("hidden"), weak));
static const nfc_native *native_of(const char *name) {
  for (const nfc_native *const *p = __start_nfc_native_lists; p && p < __stop_nfc_native_lists; p++)
    for (const nfc_native *n = *p; n && n->name; n++)
      if (!strcmp(n->name, name)) return n;
  return 0;
}

static int g_perf_refs;
static char g_perf_ctx;
static void perf_vote(void) {
  if (g_perf_refs++) return;
  HAP_power_request_t d = {0};
  d.type = HAP_power_set_DCVS_v2, d.dcvs_v2.dcvs_enable = 0, d.dcvs_v2.set_dcvs_params = 1, d.dcvs_v2.dcvs_option = HAP_DCVS_V2_PERFORMANCE_MODE;
  d.dcvs_v2.dcvs_params.target_corner = d.dcvs_v2.dcvs_params.min_corner = d.dcvs_v2.dcvs_params.max_corner = HAP_DCVS_VCORNER_TURBO;
  HAP_power_set(&g_perf_ctx, &d);
}
static void perf_release(void) { if (g_perf_refs > 0 && --g_perf_refs == 0) HAP_power_destroy(&g_perf_ctx); }

/* ---- the workers */
#define MAXT 4
#define OWN_STACK (128u << 10)   /* what a worker's own frames may take, above the fibers */
typedef struct { qurt_thread_t tid; char *stack; qurt_sem_t go; int quit; } worker_t;
static worker_t g_w[MAXT];
static qurt_sem_t g_done;
static int g_nw;
static size_t g_region;
static const nfc_launch *g_l;
static u32 g_next, g_blocks, g_step;
static int g_bad;
static void worker(void *a) {
  worker_t *w = (worker_t *)a;
  for (;;) {
    qurt_sem_down(&w->go);
    if (w->quit) break;
    /* a kernel written by hand may use the vector unit; a worker that gets none of its contexts runs the compiled kernel */
    nfc_launch own = *g_l;
    own.worker = (u32)(w - g_w);
    const int hvx = own.native && qurt_hvx_lock(QURT_HVX_MODE_128B) == 0;
    if (!hvx) own.native = 0;
    for (;;) {
      const u32 b = __atomic_fetch_add(&g_next, g_step, __ATOMIC_RELAXED);
      if (b >= g_blocks) break;
      const u32 e = g_blocks - b < g_step ? g_blocks : b + g_step;
      if (nfc_run_blocks(&own, b, e, w->stack)) __atomic_store_n(&g_bad, 1, __ATOMIC_RELAXED);
    }
    if (hvx) qurt_hvx_unlock();
    qurt_sem_up(&g_done);
  }
  qurt_thread_exit(0);
}
static void pool_stop(void) {
  for (int i = 0; i < g_nw; i++) { g_w[i].quit = 1; qurt_sem_up(&g_w[i].go); }
  for (int i = 0; i < g_nw; i++) { int st; qurt_thread_join(g_w[i].tid, &st); qurt_sem_destroy(&g_w[i].go); free(g_w[i].stack); g_w[i].stack = 0; }
  if (g_nw) qurt_sem_destroy(&g_done);
  g_nw = 0;
  g_region = 0;
}
/* n workers, each with `need` bytes for the threads of a block */
static int pool_start(int n, size_t need) {
  if (n > MAXT) n = MAXT;
  if (n < 1) n = 1;
  if (n == g_nw && need <= g_region) return 0;
  const size_t region = need > g_region ? ((need + (1u << 20)) & ~(size_t)0xfffff) : g_region;
  pool_stop();
  qurt_sem_init_val(&g_done, 0);
  for (int i = 0; i < n; i++) {
    worker_t *w = &g_w[i];
    w->quit = 0;
    if (!(w->stack = (char *)malloc(region + OWN_STACK + 256))) break;
    qurt_sem_init_val(&w->go, 0);
    qurt_thread_attr_t ta;
    qurt_thread_attr_init(&ta);
    qurt_thread_attr_set_stack_addr(&ta, w->stack);
    qurt_thread_attr_set_stack_size(&ta, (region + OWN_STACK) & ~(size_t)127);
    qurt_thread_attr_set_priority(&ta, qurt_thread_get_priority(qurt_thread_get_id()));
    if (qurt_thread_create(&w->tid, &ta, worker, w)) { qurt_sem_destroy(&w->go); free(w->stack); w->stack = 0; break; }
    g_nw = i + 1;
  }
  if (!g_nw) { qurt_sem_destroy(&g_done); return -1; }
  g_region = region;
  return 0;
}
static int launch(const nfc_launch *l, int threads) {
  const u64 blocks = (u64)l->grid[0] * l->grid[1] * l->grid[2], n = (u64)l->block[0] * l->block[1] * l->block[2];
  if (!blocks || !n || n > 1024 || blocks > 0xffffffffull) return AEE_EBADPARM;
  if (blocks < (u64)threads) threads = (int)blocks;
  if (pool_start(threads, nfc_work_size(l) + 256)) return AEE_ENOMEMORY;
  g_l = l;
  g_blocks = (u32)blocks;
  g_step = g_blocks / (8u * (u32)g_nw);
  if (!g_step) g_step = 1;
  g_next = 0;
  g_bad = 0;
  for (int i = 0; i < g_nw; i++) qurt_sem_up(&g_w[i].go);
  for (int i = 0; i < g_nw; i++) qurt_sem_down(&g_done);
  return g_bad ? AEE_EFAILED : 0;
}

/* ---- device memory: the heap, each block after a header that says where it starts. The blocks are in a list, so that the memory
 * of a client that ended without a word (it was killed) can be given back: when the program is closed, and when its next client
 * starts (NFC_OP_RESET). */
typedef struct mem { void *raw; struct mem *prev, *next; } mem_t;
static mem_t *g_mem;
static void *dev_alloc(u32 size) {
  char *raw = (char *)malloc((size_t)size + 256);
  if (!raw) return 0;
  char *p = (char *)(((uintptr_t)raw + 128 + 127) & ~(uintptr_t)127);
  mem_t *m = (mem_t *)p - 1;
  m->raw = raw; m->prev = 0; m->next = g_mem;
  if (g_mem) g_mem->prev = m;
  g_mem = m;
  return p;
}
static void dev_free(void *p) {
  if (!p) return;
  mem_t *m = (mem_t *)p - 1;
  if (m->prev) m->prev->next = m->next; else g_mem = m->next;
  if (m->next) m->next->prev = m->prev;
  free(m->raw);
}
static void dev_free_all(void) { while (g_mem) dev_free(g_mem + 1); }

/* ---- FastRPC methods */
static int g_opens;
int tg_graph_open(const char *uri, remote_handle64 *h) { perf_vote(); g_opens++; *h = (remote_handle64)(uintptr_t)malloc(1); return 0; }
int tg_graph_close(remote_handle64 h) {
  perf_release();
  if (g_opens > 0 && --g_opens == 0) { pool_stop(); dev_free_all(); }
  free((void *)(uintptr_t)h);
  return 0;
}
/* the program has no weights: the blob is a byte */
int tg_graph_load(remote_handle64 h, int offset, int total, const uint8 *chunk, int chunkLen) { return 0; }

typedef struct { const u8 *p, *end; } rd_t;
static u32 rd32(rd_t *r) { u32 v = 0; if (r->p + 4 <= r->end) { memcpy(&v, r->p, 4); r->p += 4; } else r->p = r->end + 1; return v; }
typedef struct { u8 *p, *end; int over; } wr_t;
static void wr(wr_t *w, const void *d, size_t n) { if (w->p + n > w->end) { w->over = 1; return; } memcpy(w->p, d, n); w->p += n; }
static void wr32(wr_t *w, u32 v) { wr(w, &v, 4); }
static void wrs(wr_t *w, const char *s) { const u32 n = (u32)strlen(s), pad = (4 - n % 4) % 4, z = 0; wr32(w, n); wr(w, s, n); wr(w, &z, pad); }

/* one command: its answer goes to w; the status */
static u32 command(u32 op, rd_t *r, wr_t *w, int threads) {
  switch (op) {
    case NFC_OP_INFO: {   /* module (0xffffffff: how many there are) */
      const u32 m = rd32(r);
      if (m == 0xffffffffu) { wr32(w, modules()); wr32(w, NFC_IO_BYTES); return 0; }
      if (m >= modules()) return AEE_EBADPARM;
      const nfc_module *mod = __start_nfc_modules[m];
      wr32(w, mod->nkernels);
      for (u32 i = 0; i < mod->nkernels; i++) {
        const nfc_kernel *k = &mod->kernels[i];
        wrs(w, k->name);
        wr32(w, k->args_size); wr32(w, k->shared_size); wr32(w, k->flags); wr32(w, k->nparams);
        wr(w, k->params, 8 * k->nparams);
      }
      wr32(w, mod->nvars);
      for (u32 i = 0; i < mod->nvars; i++) { wrs(w, mod->vars[i].name); wr32(w, (u32)(uintptr_t)(mod->globals + mod->vars[i].off)); wr32(w, mod->vars[i].size); }
      return w->over ? AEE_ENOMEMORY : 0;
    }
    case NFC_OP_ALLOC: {
      void *p = dev_alloc(rd32(r));
      if (!p) return AEE_ENOMEMORY;
      wr32(w, (u32)(uintptr_t)p);
      return 0;
    }
    case NFC_OP_FREE: dev_free((void *)(uintptr_t)rd32(r)); return 0;
    case NFC_OP_RESET: dev_free_all(); return 0;
    case NFC_OP_WRITE: {
      const u32 a = rd32(r), n = rd32(r);
      if (r->p + n > r->end) return AEE_EBADPARM;
      memcpy((void *)(uintptr_t)a, r->p, n);
      return 0;
    }
    case NFC_OP_READ: {
      const u32 a = rd32(r), n = rd32(r);
      wr(w, (const void *)(uintptr_t)a, n);
      return w->over ? AEE_ENOMEMORY : 0;
    }
    case NFC_OP_FILL: {
      const u32 a = rd32(r), v = rd32(r), n = rd32(r);
      memset((void *)(uintptr_t)a, (int)v, n);
      return 0;
    }
    case NFC_OP_COPY: {
      const u32 d = rd32(r), s = rd32(r), n = rd32(r);
      memmove((void *)(uintptr_t)d, (const void *)(uintptr_t)s, n);
      return 0;
    }
    case NFC_OP_LAUNCH: {   /* module, kernel, grid, block, dynamic shared bytes, argument bytes, the arguments -> microseconds, blocks by hand */
      const u32 m = rd32(r), ki = rd32(r);
      nfc_launch l;
      for (int i = 0; i < 3; i++) l.grid[i] = rd32(r);
      for (int i = 0; i < 3; i++) l.block[i] = rd32(r);
      l.dyn_shared = rd32(r);
      const u32 n = rd32(r);
      if (m >= modules() || ki >= __start_nfc_modules[m]->nkernels || r->p + n > r->end) return AEE_EBADPARM;
      l.k = &__start_nfc_modules[m]->kernels[ki];
      l.vars = __start_nfc_modules[m]->vars; l.nvars = __start_nfc_modules[m]->nvars; l.globals = __start_nfc_modules[m]->globals;
      if (n < l.k->args_size) return AEE_EBADPARM;
      static u8 args[4096] __attribute__((aligned(8)));
      if (n > sizeof args) return AEE_EBADPARM;
      memcpy(args, r->p, n);
      l.args = args;
      l.native = native_of(l.k->name);
      l.vtcm = 0;
      u32 by_hand = 0;
      l.by_hand = &by_hand;
      unsigned int vtcm_ctx = 0;
      if (l.native && l.native->vtcm) {   /* VTCM for the launch; without it the compiled kernel runs */
        compute_res_attr_t attr;
        void *p = 0;
        unsigned int got = 0;
        const unsigned int want = (l.native->vtcm + 0xffffu) & ~0xffffu;
        HAP_compute_res_attr_init(&attr);
        HAP_compute_res_attr_set_vtcm_param_v2(&attr, want, 0, 0);
        if ((vtcm_ctx = HAP_compute_res_acquire(&attr, 100000))) HAP_compute_res_attr_get_vtcm_ptr_v2(&attr, &p, &got);
        if (!p || got < want || ((uintptr_t)p & ((want < 0x10000u ? want : 0x10000u) - 1))) l.native = 0;
        else l.vtcm = (u8 *)p;
      }
      if (l.native && l.native->begin) l.native->begin(&l);
      extern u8 nfc_print_text[];
      extern u32 nfc_print_total;
      const u32 printed = nfc_print_total;
      const unsigned long long t0 = HAP_perf_get_time_us();
      const int rc = launch(&l, threads);
      const unsigned long long us = HAP_perf_get_time_us() - t0;
      if (vtcm_ctx) HAP_compute_res_release(vtcm_ctx);
      wr(w, &us, 8);
      wr32(w, by_hand);
      wr32(w, l.native != 0);
      wr32(w, printed);
      wr32(w, nfc_print_total);
      wr32(w, (u32)(uintptr_t)nfc_print_text);
      return (u32)rc;
    }
  }
  return AEE_EUNSUPPORTED;
}

int tg_graph_run(remote_handle64 h, int start, int count, int threads, int flags, const uint8 *in, int inLen, uint8 *out, int outLen,
                 uint64 *t, int tLen) {
  if (start < 0 || count < 0 || start + count > 1 || tLen < 1) return AEE_EBADPARM;   /* the program is one call */
  if (count == 0) return 0;
  if (inLen < 8 || outLen < 8) return AEE_EBADPARM;
  const unsigned long long t0 = HAP_perf_get_time_us();
  rd_t r = {in, in + inLen};
  wr_t w = {out, out + outLen, 0};
  u32 done = 0;
  const u32 magic = rd32(&r), n = rd32(&r);
  if (magic != NFC_CMD_MAGIC) return AEE_EBADPARM;
  wr32(&w, NFC_CMD_MAGIC);
  wr32(&w, 0);
  for (u32 i = 0; i < n; i++) {
    const u32 op = rd32(&r), len = rd32(&r);
    if (r.p + len > r.end || (len & 7)) break;
    rd_t c = {r.p, r.p + len};
    u8 *head = w.p;
    wr32(&w, 0);
    wr32(&w, 0);
    if (w.over) break;
    const u32 status = command(op, &c, &w, threads);
    while (((w.p - out) & 7) && w.p < w.end) *w.p++ = 0;
    const u32 bytes = (u32)(w.p - head - 8);
    memcpy(head, &status, 4);
    memcpy(head + 4, &bytes, 4);
    r.p += len;
    done++;
    if (status) break;
  }
  memcpy(out + 4, &done, 4);
  t[0] = HAP_perf_get_time_us() - t0;
  return 0;
}
