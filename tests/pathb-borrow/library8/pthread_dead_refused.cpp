// EXIT: 1
// DIAG: use-after-scope
// The lock object ended before the call: reported at the call.
#include <pthread.h>
static int f() {
  pthread_mutex_t *p;
  {
    pthread_mutex_t m = PTHREAD_MUTEX_INITIALIZER;
    p = &m;
  }
  return pthread_mutex_lock(p);
}
int main() { return f(); }
