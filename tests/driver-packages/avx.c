#include <immintrin.h>
__m256 f(__m256 a) { a = _mm256_add_ps(a, _mm256_permute2f128_ps(a, a, 1)); return a; }
int main(void) { __m256 x = _mm256_set1_ps(1); float o[8]; _mm256_storeu_ps(o, f(x)); return o[0] != 2; }
