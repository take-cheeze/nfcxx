// EXIT: 0
// A lock object that lives in the frame is a place like any other: it has to be live at the call, nothing more.
#include <pthread.h>
static int f() {
  pthread_mutex_t m = PTHREAD_MUTEX_INITIALIZER;
  pthread_mutex_lock(&m);
  pthread_mutex_unlock(&m);
  return 0;
}
int main() { return f(); }
