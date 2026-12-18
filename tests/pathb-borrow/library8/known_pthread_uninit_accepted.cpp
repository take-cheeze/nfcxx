// EXIT: 0
// KNOWN GAP (the current behaviour, not a contract): the lock calls take the lock object by address only (`addr`), so a mutex that was never
// initialized (a raw pthread_mutex_t without PTHREAD_MUTEX_INITIALIZER or pthread_mutex_init) is not reported, and neither is a null pointer.
// A std::mutex is always constructed, so only the C API has the gap.
#include <pthread.h>
static int f() {
  pthread_mutex_t m;
  pthread_mutex_lock(&m);
  pthread_mutex_unlock(&m);
  return 0;
}
int main() { return f(); }
