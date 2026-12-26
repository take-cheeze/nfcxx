/* The directive allocate with an allocator of the program for arrays of variable length in C, which have no count of their elements. */
#include <stdio.h>
#include <omp.h>
int main(void) { omp_allocator_handle_t h = omp_init_allocator(omp_default_mem_space, 0, 0); int bad = 0;
 for (int k = 1; k < 200; k += 7) { double a[k + 1], b[2][k];
#pragma omp allocate(a, b) allocator(h) align(256)
 bad += (unsigned long)a % 256 != 0 || (unsigned long)b % 256 != 0; for (int i = 0; i < k; i++) a[i] = b[0][i] = b[1][i] = i; a[k] = 1; bad += b[1][k - 1] != k - 1 || a[k - 1] != k - 1; }
 printf("%d\n", bad); omp_destroy_allocator(h); }
