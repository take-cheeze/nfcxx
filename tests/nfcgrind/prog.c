/* A program for tests/nfcgrind/run.sh: recursion, a loop, a call through the PLT, a signal handler and two threads. Its
 * own functions retire the same instructions under nfcgrind and under callgrind, which the test compares line by line. */
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

__attribute__((noinline)) static int fib(int n) {
  if (n < 2) return n;
  return fib(n - 1) + fib(n - 2);
}

__attribute__((noinline)) static long sum_squares(int n) {
  long s = 0;
  for (int i = 0; i < n; i++) s += (long)i * i;
  return s;
}

static volatile int hits;
static void on_usr1(int sig) {
  (void)sig;
  hits += 1;
}

static void *worker(void *arg) {
  long n = (long)arg;
  return (void *)sum_squares((int)n);
}

int main(int argc, char **argv) {
  int threads = argc > 1 && !strcmp(argv[1], "threads");
  signal(SIGUSR1, on_usr1);
  raise(SIGUSR1);
  long total = fib(10) + sum_squares(100);
  if (threads) {
    pthread_t t[2];
    for (long i = 0; i < 2; i++) pthread_create(&t[i], NULL, worker, (void *)(50 + i));
    for (int i = 0; i < 2; i++) {
      void *r;
      pthread_join(t[i], &r);
      total += (long)r;
    }
  }
  printf("%ld %d\n", total, hits);
  return 3;
}
