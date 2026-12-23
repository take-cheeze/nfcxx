/* Prints the machine probe and checks its sanity (see lib/prof/nfcxx_machine.c).
 * Clock, rate and bandwidth values are only checked for being there, and their order warned about: VMs vary. */
#include "nfcxx_machine.h"

#include <stdio.h>
#include <string.h>

static int failures;

#define CHECK(cond, msg)                  \
  do {                                    \
    if (!(cond)) {                        \
      printf("FAIL: %s\n", msg);          \
      failures++;                         \
    }                                     \
  } while (0)

static int line_ok(uint32_t line) {
  return line == 0 || line == 32 || line == 64 || line == 128;
}

int main(void) {
  nfcxx_machine m, q;
  char text[2048];
  size_t n;

  if (nfcxx_machine_probe(&m) != 0) {
    printf("FAIL: nfcxx_machine_probe returned an error\n");
    return 1;
  }
  n = nfcxx_machine_format(&m, text, sizeof text);
  fputs(text, stdout);
  CHECK(n < sizeof text, "format output truncated");

  CHECK(m.ncpu_affinity >= 1, "ncpu_affinity < 1");
  CHECK(m.page_size >= 4096 && (m.page_size & (m.page_size - 1)) == 0,
        "page size is not a power of two >= 4096");
  CHECK(line_ok(m.l1d_line), "L1d line size is not 32, 64 or 128");
  CHECK(line_ok(m.l2_line), "L2 line size is not 32, 64 or 128");
  CHECK(line_ok(m.l3_line), "L3 line size is not 32, 64 or 128");

  if (m.clock_ghz < 0.3 || m.clock_ghz > 6.0)
    printf("warning: clock %.3f GHz outside 0.3..6.0 (VM or unmeasured)\n", m.clock_ghz);
  if (m.mem_bw_gbs <= 0)
    printf("warning: memory bandwidth not measured\n");
#if defined(__x86_64__) || defined(__aarch64__) || defined(__i386__)
  CHECK(m.peak_gips > 0, "peak instruction rate not measured");
  CHECK(m.l1_bw_gbs > 0 && m.l1_bw8_gbs > 0, "L1 bandwidth not measured");
  CHECK(m.l2_bw_gbs > 0 && m.l2_bw8_gbs > 0, "L2 bandwidth not measured");
  CHECK(strstr(text, "\npeak instr    : ") != NULL, "no peak line");
  CHECK(strstr(text, "\nL1 bandwidth  : ") != NULL, "no L1 line");
  CHECK(strstr(text, "\nL2 bandwidth  : ") != NULL, "no L2 line");
  CHECK(strstr(text, "\nL3 bandwidth  : ") != NULL, "no L3 line");
  if (m.l3_size >= 4 * m.l2_size && m.l3_size > 0 && m.l2_size > 0)
    CHECK(m.l3_bw_gbs > 0 && m.l3_bw8_gbs > 0, "L3 bandwidth not measured");
  if (m.l3_size == 0) CHECK(m.l3_bw_gbs == 0 && m.l3_bw8_gbs == 0, "L3 bandwidth without an L3");
  if (m.peak_gips < 1.2 * m.clock_ghz)
    printf("warning: peak %.2f G instr/s is no higher than the clock (a 1-wide core, or a loaded host)\n", m.peak_gips);
  if (m.l1_bw_gbs < m.l2_bw_gbs || m.l2_bw_gbs < m.mem_bw_gbs ||
      (m.l3_bw_gbs > 0 && (m.l2_bw_gbs < m.l3_bw_gbs || m.l3_bw_gbs < m.mem_bw_gbs)))
    printf("warning: bandwidths are not L1 >= L2 >= L3 >= memory\n");
#endif

  /* the skip flags leave the figures out and say so */
  nfcxx_machine_probe_ex(&q, NFCXX_MACHINE_SKIP_CLOCK | NFCXX_MACHINE_SKIP_BW);
  nfcxx_machine_format(&q, text, sizeof text);
  CHECK(q.clock_ghz == 0 && q.peak_gips == 0 && q.l1_bw_gbs == 0 && q.l2_bw_gbs == 0 && q.l3_bw_gbs == 0 &&
            q.mem_bw_gbs == 0,
        "skipped measurements have values");
  CHECK(strstr(text, "peak instr    : not measured") && strstr(text, "L1 bandwidth  : not measured"),
        "skipped measurements are not reported as such");

  if (failures) {
    printf("FAIL tests/prof/machine (%d checks)\n", failures);
    return 1;
  }
  printf("PASS tests/prof/machine\n");
  return 0;
}
