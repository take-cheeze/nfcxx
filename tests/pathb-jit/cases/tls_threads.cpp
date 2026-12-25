// EXPECT: 0
// Thread-local data in several threads at once through code compiled in process (tests/pathb-jit/cases.sh; docs/notes/pathb-jit.md,
// "Thread-local data"): each thread gets its own copy of the template on its first use, with the initial values (a
// pointer among them, copied in after linking) and the alignment the IL asks for, and works on its own copy while the
// others work on theirs. A thread_local object with a dynamic initializer runs its constructor once per thread that
// uses it, and its destructor when that thread exits (__cxa_thread_atexit, before the thread's block is freed).
#include <pthread.h>
#include <stdint.h>

enum { NTHREAD = 6, ROUNDS = 20000 };

int global_target = 77;
thread_local int counter = 5;
thread_local int table[4] = {1, 2, 3, 4};
thread_local int *ptr = &global_target;
static __thread long gnu = 11;
alignas(64) thread_local char aligned_buf[64];

static int ctors, dtors;   // under the lock
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;

struct Tracked {
  int id;
  long sum;
  Tracked() : id(0), sum(0) { pthread_mutex_lock(&lock); id = ++ctors; pthread_mutex_unlock(&lock); }
  ~Tracked() { pthread_mutex_lock(&lock); ++dtors; pthread_mutex_unlock(&lock); }
};
thread_local Tracked tracked;

static void *addrs[NTHREAD];
// every thread alive at once: a block freed at a thread's exit is not reused yet (macOS has no pthread_barrier_t)
static pthread_cond_t here = PTHREAD_COND_INITIALIZER;
static int arrived;
static void wait_all() {
  pthread_mutex_lock(&lock);
  if (++arrived == NTHREAD) pthread_cond_broadcast(&here);
  while (arrived < NTHREAD) pthread_cond_wait(&here, &lock);
  pthread_mutex_unlock(&lock);
}

__attribute__((noinline)) static int bump(int k) {
  counter += k;
  table[k & 3] += k;
  gnu += 2;
  return counter;
}

static int check(int me) {
  int r = 0;
  if (counter != 5 || table[0] != 1 || table[3] != 4 || ptr != &global_target || *ptr != 77 || gnu != 11) r |= 1;
  if ((uintptr_t)aligned_buf % 64 != 0) r |= 2;
  for (int i = 0; i < 64; i++)
    if (aligned_buf[i] != 0) r |= 4;
  addrs[me] = &counter;
  wait_all();
  long expect = 5;
  for (int i = 1; i <= ROUNDS; i++) {
    expect += i % 7;
    if (bump(i % 7) != expect) r |= 8;
    tracked.sum += i;
  }
  if (gnu != 11 + 2L * ROUNDS) r |= 16;
  if (tracked.sum != (long)ROUNDS * (ROUNDS + 1) / 2) r |= 32;
  return r;
}

static int results[NTHREAD];

static void *run(void *p) {
  int me = (int)(intptr_t)p;
  results[me] = check(me);
  return 0;
}

int main() {
  pthread_t t[NTHREAD];
  for (int i = 1; i < NTHREAD; i++)
    pthread_create(&t[i], 0, run, (void *)(intptr_t)i);
  run((void *)0);
  for (int i = 1; i < NTHREAD; i++)
    pthread_join(t[i], 0);
  int r = 0;
  for (int i = 0; i < NTHREAD; i++) r |= results[i];
  for (int i = 0; i < NTHREAD; i++)
    for (int j = i + 1; j < NTHREAD; j++)
      if (addrs[i] == addrs[j]) r |= 64;
  pthread_mutex_lock(&lock);
  if (ctors != NTHREAD || dtors != NTHREAD - 1) r |= 128;   // the main thread's object is destroyed at exit
  pthread_mutex_unlock(&lock);
  return r;
}
