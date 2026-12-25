/* Which variant a call takes: the scores of the constructs, of kind and arch, the explicit ones, conditions, `requires`, and `target` attributes. */
#include <stdio.h>
#pragma omp requires unified_address, atomic_default_mem_order(acq_rel)
enum { YES = 1, NO = 0 };
#define V(N) int v##N(void) { return N; }
V(1) V(2) V(3) V(4) V(5) V(6) V(7) V(8) V(9) V(10) V(11) V(12) V(13) V(14) V(15) V(16) V(17) V(18)
int vt(void) { return 21; }
int vl(void) { return 22; }
int vg(void) { return 23; }

/* the constructs: the innermost counts least */
#pragma omp declare variant(v1) match(construct={parallel})
#pragma omp declare variant(v2) match(construct={for})
#pragma omp declare variant(v3) match(construct={teams, for})
#pragma omp declare variant(v4) match(construct={parallel, for}, user={condition(0)})
int a(void);
int a(void) { return 100; }

/* a selector that is a part of another one that matches is out, whatever its score */
#pragma omp declare variant(v5) match(implementation={vendor(score(100): gnu)})
#pragma omp declare variant(v6) match(implementation={vendor(score(100): gnu)}, device={kind(host)})
#pragma omp declare variant(v7) match(implementation={vendor(score(3): gnu)}, device={kind(cpu)})
int b(void);
int b(void) { return 100; }

/* of equal ones the last line */
#pragma omp declare variant(v8) match(user={condition(YES)})
#pragma omp declare variant(v9) match(user={condition(score(1 + 1): sizeof(long) == 8)})
#pragma omp declare variant(v10) match(user={condition(score(2): 1)})
#pragma omp declare variant(v11) match(user={condition(NO)})
int c(void);
int c(void) { return 100; }

#pragma omp declare variant(v12) match(implementation={atomic_default_mem_order(seq_cst)})
#pragma omp declare variant(v13) match(implementation={atomic_default_mem_order(acq_rel), unified_address})
#pragma omp declare variant(v14) match(implementation={reverse_offload})
int d(void);
int d(void) { return 100; }

/* names that nobody knows match nothing */
#pragma omp declare variant(v15) match(device={isa("nosuch"), arch(nosuch), kind(nosuch)})
#pragma omp declare variant(v16) match(implementation={vendor(nosuch)})
#pragma omp declare variant(v17) match(implementation={extension(nosuch)})
int e(void);
int e(void) { return 100; }

/* inside a variant its constructs are around it */
int in(void) { return a(); }
#pragma omp declare variant(in) match(construct={teams, parallel, for})
int out(void);
int out(void) { return 100; }

#if defined __x86_64__ && !defined __AVX2__
#pragma omp declare variant(v18) match(device={isa(avx2)})
int f(void);
int f(void) { return 100; }
__attribute__((target("avx512f"))) int avx(void) { return f(); }
__attribute__((target("avx"))) int noavx(void) { return f(); }
#pragma omp declare variant(vg) match(device={isa(sse2)})
int g(void);
int g(void) { return 100; }
#else
int avx(void) { return 18; }
int noavx(void) { return 100; }
int g(void) { return 23; }
#endif

int local(void) {
#pragma omp declare variant(vl) match(construct={parallel})
  extern int far(void);
  int r = 0;
#pragma omp parallel num_threads(1)
  r = far();
  return r * 1000 + far();
}
int far(void) { return 100; }

/* target: between the lines each function is in one */
#pragma omp declare target
#pragma omp declare variant(vt) match(construct={target})
int t(void);
int t(void) { return 100; }
int inside(void) { return t(); }
#pragma omp end declare target
int outside(void) { return t(); }

int main(void) {
  int i, r[8] = {0};
  r[0] = a();
#pragma omp parallel num_threads(1)
  r[1] = a();
#pragma omp parallel for num_threads(1)
  for (i = 0; i < 1; i++) r[2] = a();
#pragma omp teams distribute parallel for num_teams(1) num_threads(1)
  for (i = 0; i < 1; i++) r[3] = a();
#pragma omp teams distribute parallel for num_teams(1) num_threads(1)
  for (i = 0; i < 1; i++) r[4] = out();
#pragma omp target map(from: r)
  r[5] = t();
  for (i = 0; i < 6; i++) printf("%d ", r[i]);
  printf("| %d %d %d %d | %d %d %d | %d | %d %d\n", b(), c(), d(), e(), avx(), noavx(), g(), local(), inside(), outside());
  return 0;
}
