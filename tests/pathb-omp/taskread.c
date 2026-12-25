/* a task that only reads a shared scalar has its value from when the task was made, as with gcc: the loop that makes the tasks goes on */
#include <stdio.h>
int main(void) {
  int i, bad = 0, w[16], n[8];
  for (i = 0; i < 16; i++) w[i] = -1;
#pragma omp parallel num_threads(1)
#pragma omp single
  for (i = 0; i < 16; i++)
#pragma omp task
    w[i] = i;
  for (i = 0; i < 16; i++) bad += w[i] != i;
  printf("%d\n", bad);
#pragma omp parallel num_threads(3)
#pragma omp single
  {
    int k;
    for (k = 0; k < 8; k++)
#pragma omp task shared(k)
      n[k] = k * k;
  }
  for (i = 0; i < 8; i++) printf("%d ", n[i]);
  printf("\n");
  return 0;
}
