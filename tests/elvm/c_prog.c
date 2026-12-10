// EXPECT: 0
// OUT: sorted: 1 2 3 5 8 9
// OUT: strlen 5 strcmp<0 1
// A C program (C17): qsort-like insertion sort through a comparison callback, string functions.
#include <stdio.h>
#include <string.h>
static int cmp(const void* a, const void* b) { return *(const int*)a - *(const int*)b; }
static void sort(int* v, int n, int (*c)(const void*, const void*)) {
  for (int i = 1; i < n; i++)
    for (int j = i; j > 0 && c(&v[j - 1], &v[j]) > 0; j--) { int t = v[j]; v[j] = v[j - 1]; v[j - 1] = t; }
}
int main(void) {
  int v[] = {5, 3, 9, 1, 8, 2};
  sort(v, 6, cmp);
  printf("sorted:");
  for (int i = 0; i < 6; i++) printf(" %d", v[i]);
  char s[16];
  strcpy(s, "hello");
  printf("\nstrlen %zu strcmp<0 %d\n", strlen(s), strcmp("abc", s) < 0);
  return 0;
}
