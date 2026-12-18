// EXIT: 0
// The POSIX calls themselves: a lock object is taken by address, kept by nobody.
#include <pthread.h>
static pthread_mutex_t g_m = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_c = PTHREAD_COND_INITIALIZER;
static pthread_rwlock_t g_rw = PTHREAD_RWLOCK_INITIALIZER;
static int g_v;
static int f() {
  pthread_mutex_lock(&g_m);
  ++g_v;
  pthread_cond_signal(&g_c);
  pthread_cond_broadcast(&g_c);
  int r = g_v;
  pthread_mutex_unlock(&g_m);
  if (pthread_mutex_trylock(&g_m) == 0) pthread_mutex_unlock(&g_m);
  pthread_rwlock_rdlock(&g_rw);
  pthread_rwlock_unlock(&g_rw);
  pthread_rwlock_wrlock(&g_rw);
  pthread_rwlock_unlock(&g_rw);
  return r;
}
int main() { return f() - 1; }
