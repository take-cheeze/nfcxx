// The thread-local data of the code (jit.h).
#include <pthread.h>

#include <cstdlib>
#include <cstring>

#include "jit.h"

namespace pjit {

namespace {

// This thread's blocks, by the context's number. (initial-exec: no call on the way there)
struct Vec {
  void **b;
  size_t n;
};
__thread Vec vec __attribute__((tls_model("initial-exec")));
pthread_key_t key;
pthread_once_t once = PTHREAD_ONCE_INIT;

// After the destructors of thread_local objects. What another key's destructor then asks for is a new block, freed in the next round.
void leave(void *) {
  for (size_t k = 0; k < vec.n; k++) free(vec.b[k]);
  free(vec.b);
  vec = {nullptr, 0};
}
void setup() {
  if (pthread_key_create(&key, leave)) abort();
}

__attribute__((noinline)) void *make(const Tls &t) {
  if (t.id >= vec.n) {
    size_t n = t.id + 1 > 2 * vec.n ? t.id + 1 : 2 * vec.n;
    void **b = (void **)realloc(vec.b, n * sizeof *b);
    if (!b) abort();
    memset(b + vec.n, 0, (n - vec.n) * sizeof *b);
    vec = {b, n};
  }
  size_t align = t.align < 16 ? 16 : t.align, size = (t.size + align) & ~(align - 1);
  char *p = (char *)aligned_alloc(align, size);
  if (!p) abort();
  memcpy(p, t.image.data(), t.image.size());
  memset(p + t.image.size(), 0, size - t.image.size());
  pthread_once(&once, setup);
  pthread_setspecific(key, &vec);
  return vec.b[t.id] = p;
}

}  // namespace

void *tls_get(const TlsVar *v) {
  const Tls &t = *v->tls;
  void *b = t.id < vec.n ? vec.b[t.id] : nullptr;
  return (char *)(b ? b : make(t)) + v->off;
}

void tls_free(const Tls &t) {
  if (t.id >= vec.n) return;
  free(vec.b[t.id]);
  vec.b[t.id] = nullptr;
}

size_t tls_id() {
  static size_t n = 0;
  return __atomic_fetch_add(&n, 1, __ATOMIC_RELAXED);
}

}  // namespace pjit
