// The directives of two words as OpenMP 6.0 writes them, with an underscore.
#include <cstdio>
struct V { int a; };
#pragma omp declare_reduction(+ : V : omp_out.a += omp_in.a) initializer(omp_priv = V{0})
#pragma omp declare_simd
static int g(int x) { return x; }
#pragma omp declare_target
int gl = 3;
#pragma omp end declare_target
static int va(int) { return 7; }
#pragma omp declare_variant(va) match(construct = {parallel})
static int ba(int) { return 1; }
int main() { V v{0}; int x = 1;
#pragma omp parallel for reduction(+ : v)
 for (int i = 0; i < 10; i++) v.a += g(i);
#pragma omp target_enter_data map(to : x)
#pragma omp target_data map(tofrom : x)
 {
#pragma omp target
 x += gl;
#pragma omp target_update from(x)
 }
#pragma omp target_exit_data map(from : x)
 int r = 0;
 [[omp::directive(target_data map(tofrom : x))]] { x++; }
#pragma omp parallel num_threads(1)
 {
 r = ba(1);
#pragma omp cancellation_point parallel
 }
 printf("%d %d %d\n", v.a, x, r); }
