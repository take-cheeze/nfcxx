// kernel_rt.c: the scheduler of CUDA threads on a processor (NFCXX_CUDA_TARGET=cpu and hexagon, docs/notes/cuda-cpu.md). It runs the
// blocks of a launch one after another on the calling thread. A kernel that never waits runs its threads as plain calls. One that
// waits (NFC_K_SYNC) gets a fiber for each thread of the block: a thread runs until it reaches a barrier or an operation of its
// warp, and the scheduler goes on with the next one.
//
// It is C without a library but memcpy and memset, so that the same file is the host's and the DSP's.
#include "kernel_rt.h"

#include <setjmp.h>
#include <string.h>

#if defined(__x86_64__) && defined(__F16C__)
// The kernels convert halves with the processor's instructions (F16C): say so where a processor without them loads the module.
#include <unistd.h>
__attribute__((constructor)) static void nfc_need_f16c(void) {
  __builtin_cpu_init();
  if (__builtin_cpu_supports("f16c")) return;
  static const char m[] = "nfcxx-cpu: these kernels were built for a processor with F16C, which this one lacks; rebuild with NFCXX_CPU_NATIVE_HALF=0\n";
  if (write(2, m, sizeof m - 1) < 0) {}
  _exit(70);
}
#endif

enum { NFC_READY, NFC_BARRIER, NFC_XWAIT, NFC_DONE };

typedef struct nfc_sched {
  const nfc_launch *l;
  nfc_thr *thr;
  nfc_warp *warps;
  u8 *shared, *stacks;
  size_t stack;
  u32 n, nwarps;
  void *sp;          // the scheduler's own stack pointer while a fiber runs
  jmp_buf trap;      // where a trap of a kernel without fibers goes
  int fibers, trapped;
} nfc_sched;

// ---- fibers: nfc_switch(save, to) keeps the registers a call preserves on the stack, stores the stack pointer in *save and goes on
// at `to`, which an earlier nfc_switch stored or nfc_fiber_init made.
void nfc_switch(void **save, void *to);
void nfc_fiber_start(void);
#if defined(__x86_64__)
__asm__(".text\n.globl nfc_switch\n.type nfc_switch,@function\nnfc_switch:\n"
        "  pushq %rbp\n  pushq %rbx\n  pushq %r12\n  pushq %r13\n  pushq %r14\n  pushq %r15\n"
        "  movq %rsp, (%rdi)\n  movq %rsi, %rsp\n"
        "  popq %r15\n  popq %r14\n  popq %r13\n  popq %r12\n  popq %rbx\n  popq %rbp\n  ret\n"
        ".size nfc_switch,.-nfc_switch\n"
        ".globl nfc_fiber_start\n.type nfc_fiber_start,@function\nnfc_fiber_start:\n  movq %r12, %rdi\n  callq *%r13\n  ud2\n"
        ".size nfc_fiber_start,.-nfc_fiber_start\n");
static void *nfc_fiber_init(u8 *top, void (*fn)(nfc_thr *), nfc_thr *T) {
  u64 *s = (u64 *)top - 7;   // r15 r14 r13 r12 rbx rbp, and where to go
  memset(s, 0, 56);
  s[3] = (u64)(uintptr_t)T;
  s[2] = (u64)(uintptr_t)fn;
  s[6] = (u64)(uintptr_t)nfc_fiber_start;
  return s;
}
#elif defined(__aarch64__)
__asm__(".text\n.globl nfc_switch\n.type nfc_switch,%function\nnfc_switch:\n"
        "  sub sp, sp, #160\n  stp x19, x20, [sp]\n  stp x21, x22, [sp, #16]\n  stp x23, x24, [sp, #32]\n  stp x25, x26, [sp, #48]\n"
        "  stp x27, x28, [sp, #64]\n  stp x29, x30, [sp, #80]\n  stp d8, d9, [sp, #96]\n  stp d10, d11, [sp, #112]\n"
        "  stp d12, d13, [sp, #128]\n  stp d14, d15, [sp, #144]\n  mov x9, sp\n  str x9, [x0]\n  mov sp, x1\n"
        "  ldp x19, x20, [sp]\n  ldp x21, x22, [sp, #16]\n  ldp x23, x24, [sp, #32]\n  ldp x25, x26, [sp, #48]\n"
        "  ldp x27, x28, [sp, #64]\n  ldp x29, x30, [sp, #80]\n  ldp d8, d9, [sp, #96]\n  ldp d10, d11, [sp, #112]\n"
        "  ldp d12, d13, [sp, #128]\n  ldp d14, d15, [sp, #144]\n  add sp, sp, #160\n  ret\n"
        ".size nfc_switch,.-nfc_switch\n"
        ".globl nfc_fiber_start\n.type nfc_fiber_start,%function\nnfc_fiber_start:\n  mov x0, x19\n  blr x20\n  brk #1\n"
        ".size nfc_fiber_start,.-nfc_fiber_start\n");
static void *nfc_fiber_init(u8 *top, void (*fn)(nfc_thr *), nfc_thr *T) {
  u64 *s = (u64 *)top - 20;
  memset(s, 0, 160);
  s[0] = (u64)(uintptr_t)T;
  s[1] = (u64)(uintptr_t)fn;
  s[11] = (u64)(uintptr_t)nfc_fiber_start;
  return s;
}
#elif defined(__hexagon__)
__asm__(".text\n.globl nfc_switch\n.type nfc_switch,@function\n.p2align 2\nnfc_switch:\n"
        "  r29 = add(r29,#-56)\n"
        "  memd(r29+#0) = r17:16\n  memd(r29+#8) = r19:18\n  memd(r29+#16) = r21:20\n  memd(r29+#24) = r23:22\n"
        "  memd(r29+#32) = r25:24\n  memd(r29+#40) = r27:26\n  memd(r29+#48) = r31:30\n"
        "  memw(r0+#0) = r29\n  r29 = r1\n"
        "  r17:16 = memd(r29+#0)\n  r19:18 = memd(r29+#8)\n  r21:20 = memd(r29+#16)\n  r23:22 = memd(r29+#24)\n"
        "  r25:24 = memd(r29+#32)\n  r27:26 = memd(r29+#40)\n  r31:30 = memd(r29+#48)\n"
        "  r29 = add(r29,#56)\n  jumpr r31\n"
        ".size nfc_switch,.-nfc_switch\n"
        ".globl nfc_fiber_start\n.type nfc_fiber_start,@function\n.p2align 2\nnfc_fiber_start:\n  r0 = r16\n  callr r17\n"
        ".size nfc_fiber_start,.-nfc_fiber_start\n");
static void *nfc_fiber_init(u8 *top, void (*fn)(nfc_thr *), nfc_thr *T) {
  u32 *s = (u32 *)top - 14;
  memset(s, 0, 56);
  s[0] = (u32)(uintptr_t)T;
  s[1] = (u32)(uintptr_t)fn;
  s[13] = (u32)(uintptr_t)nfc_fiber_start;
  return s;
}
#else
#error "kernel_rt.c: no fiber switch for this processor"
#endif

static void nfc_wait(nfc_thr *T, u32 state) {
  nfc_sched *S = (nfc_sched *)T->rt;
  T->state = state;
  nfc_switch(&T->sp, S->sp);
}
void nfc_rt_barrier(nfc_thr *T) { nfc_wait(T, NFC_BARRIER); }
void nfc_rt_exchange(nfc_thr *T) { nfc_wait(T, NFC_XWAIT); }
void nfc_rt_trap(nfc_thr *T) {
  nfc_sched *S = (nfc_sched *)T->rt;
  S->trapped = 1;
  if (!S->fibers) longjmp(S->trap, 1);
  for (;;) nfc_wait(T, NFC_DONE);
}
static void nfc_fiber_main(nfc_thr *T) {
  nfc_sched *S = (nfc_sched *)T->rt;
  S->l->k->fn(T);
  for (;;) nfc_wait(T, NFC_DONE);
}

// The lanes of a warp that wait at an operation whose other lanes are all there: their words become the warp's, and they go on.
// absent: lanes that are not waited for.
static int nfc_resolve(nfc_warp *W, u32 absent) {
  u32 waiting = 0, alive = 0, nz = 0, ok = 0;
  for (u32 l = 0; l < W->n; l++) {
    const nfc_thr *T = W->lane[l];
    if (T->state != NFC_DONE) alive |= 1u << l;
    if (T->state == NFC_XWAIT) { waiting |= 1u << l; if (T->x_n && T->pub[0]) nz |= 1u << l; }
  }
  alive &= ~absent;
  if (!waiting) return 0;
  for (u32 l = 0; l < W->n; l++)
    if ((waiting >> l & 1) && ((W->lane[l]->x_mask & alive) & ~waiting) == 0) ok |= 1u << l;
  for (u32 l = 0; l < W->n; l++) {
    if (!(ok >> l & 1)) continue;
    nfc_thr *T = W->lane[l];
    memcpy(W->snap[l], T->pub, 4 * (T->x_n < 12 ? T->x_n : 12));   // the words it gives
    T->x_group = ((T->x_mask & alive) | 1u << l) & waiting;
    T->x_nz = nz & T->x_group;
    T->state = NFC_READY;
  }
  return ok != 0;
}

static size_t nfc_stack_size(const nfc_kernel *k) { return (((size_t)k->stack + 12288) + 4095) & ~(size_t)4095; }
static size_t nfc_threads(const nfc_launch *l) { return (size_t)l->block[0] * l->block[1] * l->block[2]; }
static size_t nfc_shared_size(const nfc_launch *l) { return ((size_t)l->k->shared_size + l->dyn_shared + 127) & ~(size_t)63; }
size_t nfc_work_size(const nfc_launch *l) {
  const size_t n = nfc_threads(l), fibers = l->k->flags & NFC_K_SYNC ? n : 1;
  size_t s = sizeof(nfc_sched) + 64 + nfc_shared_size(l);
  s += fibers * sizeof(nfc_thr) + ((fibers + 31) / 32) * sizeof(nfc_warp) + 128;
  if (l->k->flags & NFC_K_SYNC) s += n * nfc_stack_size(l->k) + 64;
  return s;
}

static void nfc_place(nfc_thr *T, nfc_sched *S, u32 i, const u32 *block3) {
  const nfc_launch *l = S->l;
  T->tid[0] = i % l->block[0];
  T->tid[1] = i / l->block[0] % l->block[1];
  T->tid[2] = i / (l->block[0] * l->block[1]);
  for (int d = 0; d < 3; d++) { T->ctaid[d] = block3[d]; T->ntid[d] = l->block[d]; T->nctaid[d] = l->grid[d]; }
  T->shared = S->shared;
  T->dyn = l->k->shared_size;
  T->args = l->args;
  T->lane = i & 31u;
  T->rt = S;
}

static void nfc_block_fibers(nfc_sched *S, const u32 *block3) {
  const u32 n = S->n;
  for (u32 i = 0; i < n; i++) {
    nfc_thr *T = &S->thr[i];
    nfc_place(T, S, i, block3);
    T->warp = &S->warps[i / 32];
    T->warp->lane[i & 31u] = T;
    T->warp->n = (i & 31u) + 1;
    T->state = NFC_READY;
    T->sp = nfc_fiber_init(S->stacks + (size_t)(i + 1) * S->stack, nfc_fiber_main, T);
  }
  u32 live = n;
  while (live) {
    int ran = 0;
    for (u32 w = 0; w < S->nwarps; w++) {
      nfc_warp *W = &S->warps[w];
      for (;;) {   // this warp, as far as it gets on its own
        int any = 0;
        for (u32 l = 0; l < W->n; l++) {
          nfc_thr *T = W->lane[l];
          if (T->state != NFC_READY) continue;
          nfc_switch(&S->sp, T->sp);
          any = 1;
          if (T->state == NFC_DONE) live--;
        }
        if (nfc_resolve(W, 0)) any = 1;
        if (!any) break;
        ran = 1;
      }
    }
    if (!live) break;
    u32 at = 0, count = 0, done = 0;
    for (u32 i = 0; i < n; i++) {
      const u32 s = S->thr[i].state;
      at += s == NFC_BARRIER;
      done += s == NFC_DONE;
      count += s == NFC_BARRIER && S->thr[i].pub[0] != 0;
    }
    if (at && at + done == n) {
      for (u32 i = 0; i < n; i++)
        if (S->thr[i].state == NFC_BARRIER) { S->thr[i].x_nz = count; S->thr[i].state = NFC_READY; }
      continue;
    }
    if (ran) continue;
    // Nothing can go on: threads wait for others that are at a barrier, or that wait for them. A GPU would hang. The lanes at a
    // barrier are taken for absent, then the barrier is opened.
    int freed = 0;
    for (u32 w = 0; w < S->nwarps; w++) {
      u32 absent = 0;
      for (u32 l = 0; l < S->warps[w].n; l++) if (S->warps[w].lane[l]->state != NFC_XWAIT) absent |= 1u << l;
      freed |= nfc_resolve(&S->warps[w], absent);
    }
    if (!freed) {
      for (u32 i = 0; i < n; i++)
        if (S->thr[i].state == NFC_BARRIER) { S->thr[i].x_nz = count; S->thr[i].state = NFC_READY; freed = 1; }
    }
    if (!freed) { S->trapped = 1; break; }
  }
}

int nfc_run_blocks(const nfc_launch *l, u64 first, u64 last, void *work) {
  u8 *p = (u8 *)(((uintptr_t)work + 63) & ~(uintptr_t)63);
  nfc_sched *S = (nfc_sched *)p;
  p += (sizeof(nfc_sched) + 63) & ~(size_t)63;
  memset(S, 0, sizeof *S);
  S->l = l;
  S->n = (u32)nfc_threads(l);
  S->fibers = (l->k->flags & NFC_K_SYNC) != 0;
  S->shared = p;
  p += nfc_shared_size(l);
  S->thr = (nfc_thr *)p;
  const u32 fibers = S->fibers ? S->n : 1;
  p += (fibers * sizeof(nfc_thr) + 63) & ~(size_t)63;
  S->nwarps = (fibers + 31) / 32;
  S->warps = (nfc_warp *)p;
  p += (S->nwarps * sizeof(nfc_warp) + 63) & ~(size_t)63;
  S->stack = nfc_stack_size(l->k);
  S->stacks = p;
  memset(S->thr, 0, fibers * sizeof(nfc_thr));
  for (u64 b = first; b < last && !S->trapped; b++) {
    const u32 block3[3] = {(u32)(b % l->grid[0]), (u32)(b / l->grid[0] % l->grid[1]), (u32)(b / ((u64)l->grid[0] * l->grid[1]))};
    if (l->native && l->native->block(l, block3)) {
      if (l->by_hand) __atomic_fetch_add(l->by_hand, 1, __ATOMIC_RELAXED);
      continue;
    }
    if (S->fibers) {
      nfc_block_fibers(S, block3);
    } else if (setjmp(S->trap) == 0) {
      nfc_thr *T = &S->thr[0];
      for (u32 i = 0; i < S->n; i++) {
        nfc_place(T, S, i, block3);
        l->k->fn(T);
      }
    }
  }
  return S->trapped;
}
