/* Run-time hardware probe for the roofline model (see nfcxx_machine.h).
 *
 * The runtime is compiled with whatever optimization the program asked for (-O0 included), so on x86-64 and aarch64 every
 * timed loop is inline asm: the compiler cannot fold, spill or vectorise it, and the numbers do not depend on the flags.
 * x86 (64 and 32 bit) and arm64 have such loops. Others use C loops with empty asm barriers, at -O2 where the compiler allows.
 *
 * Clock estimate: a chain of 10^7 dependent 64-bit register adds. A simple add has a one-cycle latency on x86 and most
 * other cores, so adds / elapsed-ns is the core clock in GHz. The addend is in a register: "add reg, imm" chains are
 * folded at register rename on recent Intel cores and would look many times faster than the clock.
 *
 * Peak instruction rate: the best of two loops of independent instructions, one of register adds on eight registers and one
 * that mixes in L1 loads (load ports add to the ALUs on wide cores). Loop counter and branch count as instructions.
 *
 * Bandwidth: reads of a buffer half the L1d size, half the L2 size, four times the L2 size but no more than half the L3 (for
 * L3), and just over the L3 size (256 MB when unknown), eight independent loads per iteration, touched once before timing.
 * The caches are measured with 8-byte loads and with the widest vector loads the CPU has; memory with the widest. All are single-thread. Each figure is the best of several runs, GB = 1e9.
 *
 * Define NFCXX_MACHINE_QUICK to make nfcxx_machine_probe() skip the timings. */
#define _POSIX_C_SOURCE 200809L
#define _GNU_SOURCE /* sched_getaffinity() and CPU_COUNT() are GNU in glibc */

#include "nfcxx_machine.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#if defined(__linux__)
#include <sched.h>
#endif
#if defined(__x86_64__) || defined(__i386__)
#include <cpuid.h>
#endif

#define NFCXX_CLOCK_ADDS 10000000u /* dependent adds per clock run */
#define NFCXX_CLOCK_RUNS 5
#define NFCXX_PEAK_ITERS 2000000u
#define NFCXX_PEAK_RUNS 7
#define NFCXX_BW_RUNS 3
#define NFCXX_CACHE_BW_RUNS 7
#define NFCXX_CACHE_BW_BYTES ((uint64_t)128 << 20) /* read per cache run */
#define NFCXX_BW_DEFAULT_BYTES ((uint64_t)256 << 20)
#define NFCXX_L1_DEFAULT_BYTES ((uint64_t)32 << 10)
#define NFCXX_L2_DEFAULT_BYTES ((uint64_t)256 << 10)

#if !defined(__x86_64__) && !defined(__aarch64__) && !defined(__i386__)
/* Sink for the C loops' values so the optimizer cannot drop the work. */
static volatile uint64_t g_sink;
#endif

static double now_s(void) {
  struct timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return (double)ts.tv_sec + (double)ts.tv_nsec * 1e-9;
}

static uint64_t sysconf_u(int name) {
  long v = sysconf(name);
  return v > 0 ? (uint64_t)v : 0;
}

/* Reads the first line of a small sysfs file. */
static int read_small(const char *path, char *out, size_t cap) {
  FILE *f = fopen(path, "r");
  int ok;
  if (!f) return 0;
  ok = fgets(out, (int)cap, f) != NULL;
  fclose(f);
  if (ok) out[strcspn(out, "\n")] = '\0';
  return ok;
}

/* "48K", "2048K", "1M" -> bytes. */
static uint64_t parse_size(const char *s) {
  char *end = NULL;
  unsigned long long v = strtoull(s, &end, 10);
  if (end == s) return 0;
  if (*end == 'K' || *end == 'k') v <<= 10;
  else if (*end == 'M' || *end == 'm') v <<= 20;
  else if (*end == 'G' || *end == 'g') v <<= 30;
  return (uint64_t)v;
}

#if defined(__linux__)
/* Fills L1d, L2 and L3 from /sys/devices/system/cpu/cpu0/cache/index*. */
static void probe_cache_sysfs(nfcxx_machine *m) {
  char path[160], type[32], size[32], line[32];
  int i;
  for (i = 0; i < 16; i++) {
    int level;
    uint64_t sz, ln;
    snprintf(path, sizeof path, "/sys/devices/system/cpu/cpu0/cache/index%d/level", i);
    if (!read_small(path, line, sizeof line)) break;
    level = atoi(line);
    snprintf(path, sizeof path, "/sys/devices/system/cpu/cpu0/cache/index%d/type", i);
    if (!read_small(path, type, sizeof type)) break;
    snprintf(path, sizeof path, "/sys/devices/system/cpu/cpu0/cache/index%d/size", i);
    if (!read_small(path, size, sizeof size)) break;
    snprintf(path, sizeof path, "/sys/devices/system/cpu/cpu0/cache/index%d/coherency_line_size", i);
    if (!read_small(path, line, sizeof line)) break;
    sz = parse_size(size);
    ln = (uint64_t)atoi(line);
    if (level == 1 && strcmp(type, "Data") == 0) {
      if (!m->l1d_size) { m->l1d_size = sz; m->l1d_line = (uint32_t)ln; }
    } else if (level == 2 && strcmp(type, "Instruction") != 0) {
      if (!m->l2_size) { m->l2_size = sz; m->l2_line = (uint32_t)ln; }
    } else if (level == 3 && strcmp(type, "Instruction") != 0) {
      if (!m->l3_size) { m->l3_size = sz; m->l3_line = (uint32_t)ln; }
    }
  }
}
#endif

/* Fills whatever sysfs did not, from the sysconf cache names. */
static void probe_cache_sysconf(nfcxx_machine *m) {
#ifdef _SC_LEVEL1_DCACHE_SIZE
  if (!m->l1d_size) m->l1d_size = sysconf_u(_SC_LEVEL1_DCACHE_SIZE);
  if (!m->l1d_line) m->l1d_line = (uint32_t)sysconf_u(_SC_LEVEL1_DCACHE_LINESIZE);
#endif
#ifdef _SC_LEVEL2_CACHE_SIZE
  if (!m->l2_size) m->l2_size = sysconf_u(_SC_LEVEL2_CACHE_SIZE);
  if (!m->l2_line) m->l2_line = (uint32_t)sysconf_u(_SC_LEVEL2_CACHE_LINESIZE);
#endif
#ifdef _SC_LEVEL3_CACHE_SIZE
  if (!m->l3_size) m->l3_size = sysconf_u(_SC_LEVEL3_CACHE_SIZE);
  if (!m->l3_line) m->l3_line = (uint32_t)sysconf_u(_SC_LEVEL3_CACHE_LINESIZE);
#endif
}

/* First "model name" line of /proc/cpuinfo. */
static void probe_model(nfcxx_machine *m) {
  char line[512];
  FILE *f = fopen("/proc/cpuinfo", "r");
  if (!f) return;
  while (fgets(line, sizeof line, f)) {
    if (strncmp(line, "model name", 10) == 0) {
      char *c = strchr(line, ':');
      size_t n;
      if (c) {
        c++;
        while (*c == ' ' || *c == '\t') c++;
        n = strcspn(c, "\n");
        if (n >= sizeof m->cpu_model) n = sizeof m->cpu_model - 1;
        memcpy(m->cpu_model, c, n);
        m->cpu_model[n] = '\0';
      }
      break;
    }
  }
  fclose(f);
}

#if defined(__x86_64__) || defined(__i386__)
/* ISA bits from CPUID. AVX and AVX512 also need the OS to save the state
 * (XCR0), so the xgetbv check is part of the result. */
static uint32_t probe_isa(void) {
  unsigned a = 0, b = 0, c = 0, d = 0;
  uint32_t f = 0;
  unsigned lo, hi;
  uint64_t xcr0;
  if (!__get_cpuid(1, &a, &b, &c, &d)) return 0;
  if (d & (1u << 26)) f |= NFCXX_ISA_SSE2;
  if (c & (1u << 20)) f |= NFCXX_ISA_SSE42;
  if (!((c >> 27) & 1) || !((c >> 28) & 1)) return f; /* OSXSAVE and AVX */
  __asm__ volatile("xgetbv" : "=a"(lo), "=d"(hi) : "c"(0));
  xcr0 = ((uint64_t)hi << 32) | lo;
  if ((xcr0 & 0x6) != 0x6) return f; /* XMM and YMM state saved by the OS */
  f |= NFCXX_ISA_AVX;
  if (__get_cpuid_max(0, NULL) < 7) return f;
  __cpuid_count(7, 0, a, b, c, d);
  if (b & (1u << 5)) f |= NFCXX_ISA_AVX2;
  if ((xcr0 & 0xe6) == 0xe6 && (b & (1u << 16))) f |= NFCXX_ISA_AVX512F;
  return f;
}
#else
static uint32_t probe_isa(void) { return 0; }
#endif

#if defined(__GNUC__)
/* The addend is read through a volatile, so no compiler can turn it into an immediate. */
static volatile uint64_t g_one = 1;

/* the asm loops need no optimization; the C ones of other architectures ask for it */
#if defined(__GNUC__) && !defined(__clang__) && !defined(__x86_64__) && !defined(__aarch64__) && !defined(__i386__)
#define NFCXX_OPT __attribute__((optimize("O2"), noinline))
#else
#define NFCXX_OPT __attribute__((noinline))
#endif

#if defined(__x86_64__)
#define NFCXX_ADD(r) "add %[one], %%" r "\n\t"
#define NFCXX_ADD8 NFCXX_ADD("rax") NFCXX_ADD("rcx") NFCXX_ADD("rdx") NFCXX_ADD("rsi") \
  NFCXX_ADD("rdi") NFCXX_ADD("r8") NFCXX_ADD("r9") NFCXX_ADD("r10")
#define NFCXX_LOAD(off, r) "mov " #off "(%[p]), %%" r "\n\t"
#define NFCXX_LOOP(body) \
  __asm__ volatile(".p2align 4\n1:\n\t" body "dec %[n]\n\tjnz 1b\n" : [n] "+r"(n) : [one] "r"(one), [p] "r"(p) \
                   : "rax", "rcx", "rdx", "rsi", "rdi", "r8", "r9", "r10", "memory")

/* Runs N iterations of one loop and returns the instructions of an iteration. */
static unsigned run_chain(uint64_t n, uint64_t one, const uint64_t *p) {
  NFCXX_LOOP(NFCXX_ADD("rax") NFCXX_ADD("rax") NFCXX_ADD("rax") NFCXX_ADD("rax")
             NFCXX_ADD("rax") NFCXX_ADD("rax") NFCXX_ADD("rax") NFCXX_ADD("rax"));
  return 8 + 2;
}
static unsigned run_adds(uint64_t n, uint64_t one, const uint64_t *p) {
  NFCXX_LOOP(NFCXX_ADD8 NFCXX_ADD8 NFCXX_ADD8);
  return 24 + 2;
}
static unsigned run_mixed(uint64_t n, uint64_t one, const uint64_t *p) {
  NFCXX_LOOP(NFCXX_ADD8 NFCXX_LOAD(0, "rax") NFCXX_LOAD(8, "rcx") NFCXX_ADD8 NFCXX_LOAD(16, "rdx")
             NFCXX_LOAD(24, "rsi") NFCXX_ADD("rdi") NFCXX_ADD("r8") NFCXX_ADD("r9") NFCXX_ADD("r10"));
  return 24 + 2;
}
#elif defined(__aarch64__)
#define NFCXX_ADD(r) "add " r ", " r ", %[one]\n\t"
#define NFCXX_ADD8 NFCXX_ADD("x9") NFCXX_ADD("x10") NFCXX_ADD("x11") NFCXX_ADD("x12") \
  NFCXX_ADD("x13") NFCXX_ADD("x14") NFCXX_ADD("x15") NFCXX_ADD("x16")
#define NFCXX_LOAD(off, r) "ldr " r ", [%[p], #" #off "]\n\t"
#define NFCXX_LOOP(body) \
  __asm__ volatile(".p2align 4\n1:\n\t" body "subs %[n], %[n], #1\n\tb.ne 1b\n" : [n] "+r"(n) \
                   : [one] "r"(one), [p] "r"(p) : "x9", "x10", "x11", "x12", "x13", "x14", "x15", "x16", "cc", "memory")

static unsigned run_chain(uint64_t n, uint64_t one, const uint64_t *p) {
  NFCXX_LOOP(NFCXX_ADD("x9") NFCXX_ADD("x9") NFCXX_ADD("x9") NFCXX_ADD("x9")
             NFCXX_ADD("x9") NFCXX_ADD("x9") NFCXX_ADD("x9") NFCXX_ADD("x9"));
  return 8 + 2;
}
static unsigned run_adds(uint64_t n, uint64_t one, const uint64_t *p) {
  NFCXX_LOOP(NFCXX_ADD8 NFCXX_ADD8 NFCXX_ADD8);
  return 24 + 2;
}
static unsigned run_mixed(uint64_t n, uint64_t one, const uint64_t *p) {
  NFCXX_LOOP(NFCXX_ADD8 NFCXX_LOAD(0, "x9") NFCXX_LOAD(8, "x10") NFCXX_ADD8 NFCXX_LOAD(16, "x11")
             NFCXX_LOAD(24, "x12") NFCXX_ADD("x13") NFCXX_ADD("x14") NFCXX_ADD("x15") NFCXX_ADD("x16"));
  return 24 + 2;
}
#elif defined(__i386__)
/* Three scratch registers are left beside the operands, so 24 adds would be three dependency chains: at most three a cycle.
 * lea does not read its destination, so its results are independent. No operand needs ebx (the PIC register). */
#define NFCXX_LEA(r) "lea (%[p],%[p]), %%" r "\n\t"
#define NFCXX_LEA4 NFCXX_LEA("eax") NFCXX_LEA("ecx") NFCXX_LEA("edx") NFCXX_LEA("eax")
#define NFCXX_LEA8 NFCXX_LEA4 NFCXX_LEA4
#define NFCXX_LOAD(off, r) "mov " #off "(%[p]), %%" r "\n\t"
#define NFCXX_LOOP(body) \
  __asm__ volatile(".p2align 4\n1:\n\t" body "dec %[n]\n\tjnz 1b\n" : [n] "+r"(count) : [p] "r"(p) \
                   : "eax", "ecx", "edx", "cc", "memory")

static unsigned run_chain(uint64_t n, uint64_t one, const uint64_t *p) {
  uint32_t count = (uint32_t)n, addend = (uint32_t)one, x = 0;
  (void)p;
  __asm__ volatile(".p2align 4\n1:\n\tadd %[one], %[x]\n\tadd %[one], %[x]\n\tadd %[one], %[x]\n\tadd %[one], %[x]\n\t"
                   "add %[one], %[x]\n\tadd %[one], %[x]\n\tadd %[one], %[x]\n\tadd %[one], %[x]\n\tdec %[n]\n\tjnz 1b\n"
                   : [n] "+r"(count), [x] "+r"(x) : [one] "r"(addend) : "cc");
  return 8 + 2;
}
static unsigned run_adds(uint64_t n, uint64_t one, const uint64_t *p) {
  uint32_t count = (uint32_t)n;
  (void)one;
  NFCXX_LOOP(NFCXX_LEA8 NFCXX_LEA8 NFCXX_LEA8);
  return 24 + 2;
}
static unsigned run_mixed(uint64_t n, uint64_t one, const uint64_t *p) {
  uint32_t count = (uint32_t)n;
  (void)one;
  NFCXX_LOOP(NFCXX_LEA8 NFCXX_LOAD(0, "eax") NFCXX_LOAD(8, "ecx") NFCXX_LEA8 NFCXX_LOAD(16, "edx") NFCXX_LOAD(24, "eax")
             NFCXX_LEA4);
  return 24 + 2;
}
#else
#define NFCXX_KEEP(v) __asm__ volatile("" : "+r"(v))
NFCXX_OPT static unsigned run_chain(uint64_t n, uint64_t one, const uint64_t *p) {
  uint64_t x = 0;
  (void)p;
  do {
    int i;
    for (i = 0; i < 8; i++) { x += one; NFCXX_KEEP(x); }
  } while (--n != 0);
  g_sink = x;
  return 8; /* the loop overhead depends on the compiler: not counted */
}
NFCXX_OPT static unsigned run_adds(uint64_t n, uint64_t one, const uint64_t *p) {
  uint64_t a = 0, b = 1, c = 2, d = 3;
  (void)p;
  do {
    a += one; NFCXX_KEEP(a); b += one; NFCXX_KEEP(b); c += one; NFCXX_KEEP(c); d += one; NFCXX_KEEP(d);
    a += one; NFCXX_KEEP(a); b += one; NFCXX_KEEP(b); c += one; NFCXX_KEEP(c); d += one; NFCXX_KEEP(d);
  } while (--n != 0);
  g_sink = a + b + c + d;
  return 8;
}
NFCXX_OPT static unsigned run_mixed(uint64_t n, uint64_t one, const uint64_t *p) { return run_adds(n, one, p); }
#endif

typedef unsigned (*nfcxx_loop_fn)(uint64_t, uint64_t, const uint64_t *);

/* Instructions per ns (that is, G instructions per second) of ITERS iterations of LOOP, best of RUNS. */
static double loop_rate(nfcxx_loop_fn loop, uint64_t iters, int runs) {
  static uint64_t words[8];
  double best = 1e30;
  unsigned insns = 0;
  int r;
  for (r = 0; r < runs; r++) {
    uint64_t one = g_one;
    double t0 = now_s();
    insns = loop(iters, one, words);
    double t = now_s() - t0;
    if (t < best) best = t;
  }
  return best > 0 ? (double)iters * insns / best / 1e9 : 0.0;
}

static double measure_clock_ghz(void) {
  double rate = loop_rate(run_chain, NFCXX_CLOCK_ADDS / 8, NFCXX_CLOCK_RUNS);
#if defined(__x86_64__) || defined(__aarch64__) || defined(__i386__)
  rate *= 8.0 / 10.0; /* the adds of the chain only: the counter and branch run beside it */
#endif
  return rate;
}

static double measure_peak_gips(void) {
  double a = loop_rate(run_adds, NFCXX_PEAK_ITERS, NFCXX_PEAK_RUNS);
  double m = loop_rate(run_mixed, NFCXX_PEAK_ITERS, NFCXX_PEAK_RUNS);
  return a > m ? a : m;
}

/* One pass over BYTES (a multiple of 512) at P with WIDTH-byte loads, eight per iteration. */
NFCXX_OPT static void read_pass(const unsigned char *p, uint64_t bytes, unsigned width) {
  const unsigned char *end = p + bytes;
#if defined(__x86_64__) || defined(__i386__)
#if defined(__x86_64__)
#define NFCXX_PASS_GPR "rax", "rcx", "rdx", "rsi", "rdi", "r8", "r9", "r10",
#else
#define NFCXX_PASS_GPR
#endif
#if defined(__SSE__)
#define NFCXX_PASS_XMM "xmm0", "xmm1", "xmm2", "xmm3", "xmm4", "xmm5", "xmm6", "xmm7",
#else /* a 32-bit compile without SSE keeps nothing there, and GCC refuses the names */
#define NFCXX_PASS_XMM
#endif
#define NFCXX_PASS(insn, step, r0, r1, r2, r3, r4, r5, r6, r7, o1, o2, o3, o4, o5, o6, o7)                        \
  __asm__ volatile(".p2align 4\n1:\n\t" insn " (%[p]), %%" r0 "\n\t" insn " " o1 "(%[p]), %%" r1 "\n\t"          \
                   insn " " o2 "(%[p]), %%" r2 "\n\t" insn " " o3 "(%[p]), %%" r3 "\n\t"                         \
                   insn " " o4 "(%[p]), %%" r4 "\n\t" insn " " o5 "(%[p]), %%" r5 "\n\t"                         \
                   insn " " o6 "(%[p]), %%" r6 "\n\t" insn " " o7 "(%[p]), %%" r7 "\n\t"                         \
                   "add $" step ", %[p]\n\tcmp %[end], %[p]\n\tjb 1b\n" : [p] "+r"(p) : [end] "r"(end)           \
                   : NFCXX_PASS_GPR NFCXX_PASS_XMM "cc", "memory")
  if (width == 64)
    NFCXX_PASS("vmovdqu64", "512", "zmm0", "zmm1", "zmm2", "zmm3", "zmm4", "zmm5", "zmm6", "zmm7",
               "64", "128", "192", "256", "320", "384", "448");
  else if (width == 32)
    NFCXX_PASS("vmovdqu", "256", "ymm0", "ymm1", "ymm2", "ymm3", "ymm4", "ymm5", "ymm6", "ymm7",
               "32", "64", "96", "128", "160", "192", "224");
  else if (width == 16)
    NFCXX_PASS("movdqu", "128", "xmm0", "xmm1", "xmm2", "xmm3", "xmm4", "xmm5", "xmm6", "xmm7",
               "16", "32", "48", "64", "80", "96", "112");
#if defined(__i386__)
  else if (width == 8) /* eight-byte loads, as on 64 bits: a 32-bit program's come from SSE2 */
    NFCXX_PASS("movq", "64", "xmm0", "xmm1", "xmm2", "xmm3", "xmm4", "xmm5", "xmm6", "xmm7",
               "8", "16", "24", "32", "40", "48", "56");
  else /* no SSE2 */
    for (; p < end; p += 16)
      __asm__ volatile("mov (%[p]), %%eax\n\tmov 4(%[p]), %%ecx\n\tmov 8(%[p]), %%edx\n\tmov 12(%[p]), %%eax"
                       : : [p] "r"(p) : "eax", "ecx", "edx", "memory");
#else
  else
    NFCXX_PASS("mov", "64", "rax", "rcx", "rdx", "rsi", "rdi", "r8", "r9", "r10", "8", "16", "24", "32", "40", "48", "56");
#endif
  if (width >= 32) __asm__ volatile("vzeroupper");
#elif defined(__aarch64__)
  if (width == 16)
    __asm__ volatile(".p2align 4\n1:\n\tldp q0, q1, [%[p]]\n\tldp q2, q3, [%[p], #32]\n\tldp q4, q5, [%[p], #64]\n\t"
                     "ldp q6, q7, [%[p], #96]\n\tadd %[p], %[p], #128\n\tcmp %[p], %[end]\n\tb.lo 1b\n"
                     : [p] "+r"(p) : [end] "r"(end) : "v0", "v1", "v2", "v3", "v4", "v5", "v6", "v7", "cc", "memory");
  else
    __asm__ volatile(".p2align 4\n1:\n\tldr x9, [%[p]]\n\tldr x10, [%[p], #8]\n\tldr x11, [%[p], #16]\n\t"
                     "ldr x12, [%[p], #24]\n\tldr x13, [%[p], #32]\n\tldr x14, [%[p], #40]\n\tldr x15, [%[p], #48]\n\t"
                     "ldr x16, [%[p], #56]\n\tadd %[p], %[p], #64\n\tcmp %[p], %[end]\n\tb.lo 1b\n"
                     : [p] "+r"(p) : [end] "r"(end)
                     : "x9", "x10", "x11", "x12", "x13", "x14", "x15", "x16", "cc", "memory");
#else
  const uint64_t *q = (const uint64_t *)p, *qend = (const uint64_t *)end;
  uint64_t a0 = 0, a1 = 0, a2 = 0, a3 = 0;
  (void)width;
  for (; q < qend; q += 4) {
    a0 += q[0]; a1 += q[1]; a2 += q[2]; a3 += q[3];
  }
  g_sink = a0 + a1 + a2 + a3;
#endif
}

static unsigned vec_width(uint32_t isa) {
#if defined(__x86_64__) || defined(__i386__)
  if (isa & NFCXX_ISA_AVX512F) return 64;
  if (isa & NFCXX_ISA_AVX) return 32;
#if defined(__i386__)
  if (!(isa & NFCXX_ISA_SSE2)) return 4;
#endif
  return 16;
#elif defined(__aarch64__)
  (void)isa;
  return 16;
#else
  (void)isa;
  return 8;
#endif
}

/* GB/s of reading a BYTES buffer repeatedly, TOTAL bytes a run (at least one pass), best of RUNS. */
static double measure_bw_gbs(uint64_t bytes, unsigned width, uint64_t total, int runs) {
  void *buf = NULL;
  double best = 1e30;
  uint64_t passes, i;
  int r;
  bytes &= ~(uint64_t)511;
  if (bytes < 512) return 0.0;
  if (posix_memalign(&buf, 64, (size_t)bytes) != 0) return 0.0;
  memset(buf, 0x5a, (size_t)bytes); /* first touch, so pages are mapped */
  passes = total / bytes;
  if (passes < 1) passes = 1;
  for (r = 0; r < runs; r++) {
    double t0 = now_s();
    for (i = 0; i < passes; i++) read_pass((const unsigned char *)buf, bytes, width);
    double t = now_s() - t0;
    if (t < best) best = t;
  }
  free(buf);
  return best > 0 ? (double)bytes * (double)passes / best / 1e9 : 0.0;
}

static void measure_bandwidths(nfcxx_machine *m) {
  uint64_t l1 = m->l1d_size ? m->l1d_size / 2 : NFCXX_L1_DEFAULT_BYTES / 2;
  uint64_t l2 = m->l2_size ? m->l2_size / 2 : NFCXX_L2_DEFAULT_BYTES / 2;
  /* Not half the L3: a VM can report far more than one core gets (504 MiB against a plateau that ends below 128), and the
   * L3 is shared. Four times the L2 is past it; a buffer under twice the L2 would partly stay there, so no figure then. */
  uint64_t l2_full = 2 * l2, l3 = m->l3_size / 2 < 4 * l2_full ? m->l3_size / 2 : 4 * l2_full;
  /* just over the L3: a larger buffer costs page faults and time on machines with a big L3 */
  uint64_t mem = m->l3_size ? m->l3_size + ((uint64_t)1 << 20) : NFCXX_BW_DEFAULT_BYTES;
  unsigned w = vec_width(m->isa_flags), narrow = w < 8 ? w : 8;
  m->bw_vec_bytes = w;
  m->l1_bw8_gbs = measure_bw_gbs(l1, narrow, NFCXX_CACHE_BW_BYTES, NFCXX_CACHE_BW_RUNS);
  m->l2_bw8_gbs = measure_bw_gbs(l2, narrow, NFCXX_CACHE_BW_BYTES, NFCXX_CACHE_BW_RUNS);
  m->l1_bw_gbs = w > 8 ? measure_bw_gbs(l1, w, NFCXX_CACHE_BW_BYTES, NFCXX_CACHE_BW_RUNS) : m->l1_bw8_gbs;
  m->l2_bw_gbs = w > 8 ? measure_bw_gbs(l2, w, NFCXX_CACHE_BW_BYTES, NFCXX_CACHE_BW_RUNS) : m->l2_bw8_gbs;
  if (m->l3_size && l3 >= 2 * l2_full) {
    m->l3_bw8_gbs = measure_bw_gbs(l3, narrow, NFCXX_CACHE_BW_BYTES, NFCXX_CACHE_BW_RUNS);
    m->l3_bw_gbs = w > 8 ? measure_bw_gbs(l3, w, NFCXX_CACHE_BW_BYTES, NFCXX_CACHE_BW_RUNS) : m->l3_bw8_gbs;
  }
  m->mem_bw_gbs = measure_bw_gbs(mem, w, 0, NFCXX_BW_RUNS);
}
#else /* needs GNU asm */
static double measure_clock_ghz(void) { return 0.0; }
static double measure_peak_gips(void) { return 0.0; }
static void measure_bandwidths(nfcxx_machine *m) { (void)m; }
#endif

int nfcxx_machine_probe_ex(nfcxx_machine *m, unsigned flags) {
  long v;
  if (!m) return -1;
  memset(m, 0, sizeof *m);

  v = sysconf(_SC_NPROCESSORS_ONLN);
  m->ncpu_online = v > 0 ? (int)v : 1;
  m->ncpu_affinity = m->ncpu_online;
#if defined(__linux__)
  {
    cpu_set_t set;
    CPU_ZERO(&set);
    if (sched_getaffinity(0, sizeof set, &set) == 0) {
      int cnt = CPU_COUNT(&set);
      if (cnt >= 1) m->ncpu_affinity = cnt;
    }
  }
  probe_cache_sysfs(m);
#endif
  probe_cache_sysconf(m);

  m->page_size = sysconf_u(_SC_PAGESIZE);
  if (!m->page_size) m->page_size = 4096;
  m->phys_mem = sysconf_u(_SC_PHYS_PAGES) * m->page_size;

  probe_model(m);
  m->isa_flags = probe_isa();

  if (!(flags & NFCXX_MACHINE_SKIP_CLOCK)) {
    m->clock_ghz = measure_clock_ghz();
    m->peak_gips = measure_peak_gips();
  }
  if (!(flags & NFCXX_MACHINE_SKIP_BW)) measure_bandwidths(m);
  return 0;
}

int nfcxx_machine_probe(nfcxx_machine *m) {
#ifdef NFCXX_MACHINE_QUICK
  return nfcxx_machine_probe_ex(m, NFCXX_MACHINE_SKIP_CLOCK | NFCXX_MACHINE_SKIP_BW);
#else
  return nfcxx_machine_probe_ex(m, 0);
#endif
}

/* Appends formatted text to a bounded buffer, keeping the full length. */
struct outbuf {
  char *buf;
  size_t cap;
  size_t len;
};

static void outf(struct outbuf *o, const char *fmt, ...) {
  va_list ap;
  size_t room = o->len < o->cap ? o->cap - o->len : 0;
  int n;
  va_start(ap, fmt);
  n = vsnprintf(room ? o->buf + o->len : NULL, room, fmt, ap);
  va_end(ap);
  if (n > 0) o->len += (size_t)n;
}

static void cache_line(struct outbuf *o, const char *name, uint64_t size, uint32_t line) {
  if (size)
    outf(o, "%-14s: %llu KiB, line %u B\n", name, (unsigned long long)(size >> 10), (unsigned)line);
  else
    outf(o, "%-14s: unknown\n", name);
}

static void cache_bw(struct outbuf *o, const char *name, double wide, double narrow, unsigned width) {
  if (wide > 0)
    outf(o, "%-14s: %.2f GB/s (%u-byte loads; %.2f with 8-byte)\n", name, wide, width, narrow);
  else
    outf(o, "%-14s: not measured\n", name);
}

size_t nfcxx_machine_format(const nfcxx_machine *m, char *buf, size_t cap) {
  struct outbuf o;
  o.buf = buf;
  o.cap = cap;
  o.len = 0;
  if (cap) buf[0] = '\0';
  if (!m) return 0;

  outf(&o, "%-14s: %s\n", "cpu model", m->cpu_model[0] ? m->cpu_model : "unknown");
  outf(&o, "%-14s: %d online, %d in affinity mask\n", "cpus", m->ncpu_online, m->ncpu_affinity);
  cache_line(&o, "L1d cache", m->l1d_size, m->l1d_line);
  cache_line(&o, "L2 cache", m->l2_size, m->l2_line);
  cache_line(&o, "L3 cache", m->l3_size, m->l3_line);
  outf(&o, "%-14s: %llu B\n", "page size", (unsigned long long)m->page_size);
  outf(&o, "%-14s: %llu MiB\n", "physical mem", (unsigned long long)(m->phys_mem >> 20));
  outf(&o, "%-14s: ", "isa");
  if (!m->isa_flags) outf(&o, "none");
  if (m->isa_flags & NFCXX_ISA_SSE2) outf(&o, "sse2 ");
  if (m->isa_flags & NFCXX_ISA_SSE42) outf(&o, "sse4.2 ");
  if (m->isa_flags & NFCXX_ISA_AVX) outf(&o, "avx ");
  if (m->isa_flags & NFCXX_ISA_AVX2) outf(&o, "avx2 ");
  if (m->isa_flags & NFCXX_ISA_AVX512F) outf(&o, "avx512f ");
  outf(&o, "\n");
  if (m->clock_ghz > 0)
    outf(&o, "%-14s: %.3f GHz (dependent add chain)\n", "clock", m->clock_ghz);
  else
    outf(&o, "%-14s: not measured\n", "clock");
  if (m->peak_gips > 0)
    outf(&o, "%-14s: %.2f G instr/s (independent adds and loads)\n", "peak instr", m->peak_gips);
  else
    outf(&o, "%-14s: not measured\n", "peak instr");
  cache_bw(&o, "L1 bandwidth", m->l1_bw_gbs, m->l1_bw8_gbs, m->bw_vec_bytes);
  cache_bw(&o, "L2 bandwidth", m->l2_bw_gbs, m->l2_bw8_gbs, m->bw_vec_bytes);
  cache_bw(&o, "L3 bandwidth", m->l3_bw_gbs, m->l3_bw8_gbs, m->bw_vec_bytes);
  if (m->mem_bw_gbs > 0)
    outf(&o, "%-14s: %.2f GB/s (streaming read)\n", "mem bandwidth", m->mem_bw_gbs);
  else
    outf(&o, "%-14s: not measured\n", "mem bandwidth");
  return o.len;
}
