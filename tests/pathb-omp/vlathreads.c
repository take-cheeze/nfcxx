// arrays of variable length in threads: each has its own pool, which is freed when the thread ends.
#include <malloc.h>
#include <pthread.h>
#include <stdio.h>
static int depth(int n, int d) {
  int a[n], s = 0;
  for (int i = 0; i < n; i++) a[i] = d;
  if (d > 0) s = depth(n % 97 + 5, d - 1);
  for (int i = 0; i < n; i++) s += a[i] != d;
  return s;
}
static void *run(void *p) {
  long s = 0;
  for (int i = 0; i < 2000; i++) s += depth(i % 50 + 1, i % 7);
  { int big[20000]; for (int i = 0; i < 20000; i++) big[i] = i; s += big[19999] != 19999; }
  return (void *)(s + (long)p);
}
static void *once(void *p) { int a[(long)p]; a[0] = 1; return (void *)(long)!a[0]; }
int main(void) {
  pthread_t t[4];
  void *r;
  long bad = 0;
  for (int i = 0; i < 4; i++) pthread_create(&t[i], NULL, run, NULL);
  for (int i = 0; i < 4; i++) { pthread_join(t[i], &r); bad += (long)r; }
  for (int i = 0; i < 2000; i++) { pthread_create(&t[0], NULL, once, (void *)(i + 1L)); pthread_join(t[0], &r); bad += (long)r; }
  printf("%ld %d\n", bad, (int)mallinfo2().uordblks < 1000000);
  return 0;
}
