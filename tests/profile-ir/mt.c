/* tests/profile-ir/run.sh: per-thread counters (no lost updates), a shared object linked in and one opened with dlopen
 * (one file for all, the dlopen'd one's counts kept after dlclose), and fork (the child writes its own file). */
#include <dlfcn.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/wait.h>
#include <unistd.h>

int lib_add(int a, int b); /* mtlib.c, linked */

static volatile long sink;

static void tick(void) {
  sink++;
}

static void *worker(void *arg) {
  long n = (long)arg;
  for (long i = 0; i < n; i++) tick();
  sink += lib_add(1, 2);
  return NULL;
}

int main(int argc, char **argv) {
  enum { NT = 8, N = 200000 };
  pthread_t t[NT];
  for (int i = 0; i < NT; i++) pthread_create(&t[i], NULL, worker, (void *)(long)N);
  for (int i = 0; i < NT; i++) pthread_join(t[i], NULL);
  if (argc > 1) { /* the plugin: mtplug.so, its function run 7 times, then closed */
    void *h = dlopen(argv[1], RTLD_NOW);
    if (!h) return 2;
    int (*plug)(int) = (int (*)(int))dlsym(h, "plug_twice");
    for (int i = 0; i < 7; i++) sink += plug(i);
    dlclose(h);
  }
  pid_t p = fork();
  if (p == 0) {
    for (int i = 0; i < 3; i++) tick();
    exit(0);
  }
  waitpid(p, NULL, 0);
  printf("%ld\n", sink);
  return 0;
}
