// kernel_rt.c: the scheduler of CUDA threads on a processor (NFCXX_CUDA_TARGET=cpu and hexagon, docs/notes/cuda-cpu.md). It runs the
// blocks of a launch one after another on the calling thread. A kernel that never waits runs its threads as plain calls. One that
// waits (NFC_K_SYNC) gets a fiber for each thread of the block: a thread runs until it reaches a barrier or an operation of its
// warp, and the scheduler goes on with the next one.
//
// It is C without a library but memcpy and memset, so that the same file is the host's and the DSP's.
#include "kernel_rt.h"

#include <setjmp.h>
#include <stdarg.h>
#include <stdio.h>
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
  u32 n, nwarps, live;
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
// (two stores or two loads to a packet: an operation of a warp is this switch once for every lane)
__asm__(".text\n.globl nfc_switch\n.type nfc_switch,@function\n.p2align 4\nnfc_switch:\n"
        "  { r29 = add(r29,#-56); memd(r29+#-56) = r17:16; memd(r29+#-48) = r19:18 }\n"
        "  { memd(r29+#16) = r21:20; memd(r29+#24) = r23:22 }\n"
        "  { memd(r29+#32) = r25:24; memd(r29+#40) = r27:26 }\n"
        "  { memd(r29+#48) = r31:30; memw(r0+#0) = r29 }\n"
        "  { r17:16 = memd(r1+#0); r19:18 = memd(r1+#8) }\n"
        "  { r21:20 = memd(r1+#16); r23:22 = memd(r1+#24) }\n"
        "  { r25:24 = memd(r1+#32); r27:26 = memd(r1+#40) }\n"
        "  { r31:30 = memd(r1+#48); r29 = add(r1,#56) }\n"
        "  { jumpr r31 }\n"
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

// The thread stops in `state`. The warp keeps its lanes as masks (ready, alive, waiting, nz: waiting with a first word that is not
// zero). The next lane of the warp that can run goes on straight from here; the scheduler only when there is none.
static void nfc_wait(nfc_thr *T, u32 state) {
  nfc_sched *S = (nfc_sched *)T->rt;
  nfc_warp *W = T->warp;
  const u32 bit = 1u << T->lane;
  T->state = state;
  if (state == NFC_XWAIT) {
    W->waiting |= bit;
    if (T->x_n && T->pub[0]) W->nz |= bit;
  } else if (state == NFC_DONE && (W->alive & bit)) {
    W->alive &= ~bit;
    S->live--;
  }
  if (W->ready) {
    const u32 l = (u32)__builtin_ctz(W->ready);
    W->ready &= W->ready - 1;
    nfc_switch(&T->sp, W->lane[l]->sp);
  } else {
    nfc_switch(&T->sp, S->sp);
  }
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
  const u32 waiting = W->waiting, alive = W->alive & ~absent, nz = W->nz;
  if (!waiting) return 0;
  u32 ok = waiting;
  if (waiting != alive) {   // not every lane is there: the ones whose own lanes are
    ok = 0;
    for (u32 g = waiting; g; g &= g - 1) {
      const u32 l = (u32)__builtin_ctz(g);
      if (((W->lane[l]->x_mask & alive) & ~waiting) == 0) ok |= 1u << l;
    }
    if (!ok) return 0;
  }
  W->red_group = 0;   // the words change: a reduction of the operation before is gone
  for (u32 g = ok; g; g &= g - 1) {
    const u32 l = (u32)__builtin_ctz(g);
    nfc_thr *T = W->lane[l];
    W->first[l] = T->pub[0];   // the words it gives
    if (T->x_n > 1) memcpy(W->snap[l], T->pub, 4 * (T->x_n < 12 ? T->x_n : 12));
    T->x_group = ((T->x_mask & alive) | 1u << l) & waiting;
    T->x_nz = nz & T->x_group;
    T->state = NFC_READY;
  }
  W->waiting &= ~ok;
  W->nz &= ~ok;
  W->ready |= ok;
  return 1;
}

// A fiber's stack: what the kernel needs and 12 KB, and a page for where it starts. Stacks that start a multiple of a page apart
// have the part that is in use in the same sets of a cache, which then holds a few of them only: nfc_stack_shift spreads the
// starts over a page, and the stacks are an odd count of pages apart (512 KB apart, a DSP took twice the time of 508 KB).
static size_t nfc_stack_size(const nfc_kernel *k) { return ((((size_t)k->stack + 12288) + 4095 + 4096) & ~(size_t)4095) | 4096; }
static size_t nfc_stack_shift(u32 i) { return (size_t)((i * 37u) & 63u) * 64u; }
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

static void nfc_release(nfc_thr *T, u32 count) { T->x_nz = count; T->state = NFC_READY; T->warp->ready |= 1u << T->lane; }

static void nfc_block_fibers(nfc_sched *S, const u32 *block3) {
  const u32 n = S->n;
  for (u32 i = 0; i < n; i++) {
    nfc_thr *T = &S->thr[i];
    nfc_warp *W = &S->warps[i / 32];
    nfc_place(T, S, i, block3);
    T->warp = W;
    W->lane[i & 31u] = T;
    W->n = (i & 31u) + 1;
    W->red_group = W->waiting = W->nz = 0;
    W->ready = W->alive = 0xffffffffu >> (31u - (i & 31u));
    T->state = NFC_READY;
    T->sp = nfc_fiber_init(S->stacks + (size_t)(i + 1) * S->stack - nfc_stack_shift(i), nfc_fiber_main, T);
  }
  S->live = n;
  while (S->live) {
    int ran = 0;
    for (u32 w = 0; w < S->nwarps; w++) {
      nfc_warp *W = &S->warps[w];
      for (;;) {   // this warp, as far as it gets on its own: its lanes in turn, each handing on to the next
        int any = 0;
        if (W->ready) {
          const u32 l = (u32)__builtin_ctz(W->ready);
          W->ready &= W->ready - 1;
          nfc_switch(&S->sp, W->lane[l]->sp);
          any = 1;
        }
        if (nfc_resolve(W, 0)) any = 1;
        if (!any) break;
        ran = 1;
      }
    }
    if (!S->live) break;
    u32 at = 0, count = 0, done = 0;
    for (u32 i = 0; i < n; i++) {
      const u32 s = S->thr[i].state;
      at += s == NFC_BARRIER;
      done += s == NFC_DONE;
      count += s == NFC_BARRIER && S->thr[i].pub[0] != 0;
    }
    if (at && at + done == n) {
      for (u32 i = 0; i < n; i++)
        if (S->thr[i].state == NFC_BARRIER) nfc_release(&S->thr[i], count);
      continue;
    }
    if (ran) continue;
    // Nothing can go on: threads wait for others that are at a barrier, or that wait for them. A GPU would hang. The lanes at a
    // barrier are taken for absent, then the barrier is opened.
    int freed = 0;
    for (u32 w = 0; w < S->nwarps; w++) freed |= nfc_resolve(&S->warps[w], ~S->warps[w].waiting);
    if (!freed) {
      for (u32 i = 0; i < n; i++)
        if (S->thr[i].state == NFC_BARRIER) { nfc_release(&S->thr[i], count); freed = 1; }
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

// ---- a kernel's printf: the C library's on a host. A DSP has no output of its own: the text is kept in a ring, and a launch's
// answer says where its part is (lib/cuda/cpu/hexagon/skel.c), which the host's runtime then prints.
#ifdef __hexagon__
#include "hexagon/hexagon_protocol.h"
u8 nfc_print_text[NFC_PRINT_BYTES];
u32 nfc_print_total;
int nfc_rt_printf(nfc_thr *T, const char *format, ...) {
  (void)T;
  char b[1024];
  va_list ap;
  va_start(ap, format);
  int n = vsnprintf(b, sizeof b, format, ap);
  va_end(ap);
  if (n <= 0) return n;
  if (n >= (int)sizeof b) n = (int)sizeof b - 1;
  const u32 at = __sync_fetch_and_add(&nfc_print_total, (u32)n) % NFC_PRINT_BYTES;
  const u32 first = (u32)n < NFC_PRINT_BYTES - at ? (u32)n : NFC_PRINT_BYTES - at;
  memcpy(nfc_print_text + at, b, first);
  memcpy(nfc_print_text, b + first, (u32)n - first);
  return n;
}
#else
int nfc_rt_printf(nfc_thr *T, const char *format, ...) {
  (void)T;
  va_list ap;
  va_start(ap, format);
  const int n = vprintf(format, ap);
  va_end(ap);
  return n;
}
#endif
