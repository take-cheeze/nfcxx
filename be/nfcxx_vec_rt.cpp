// The __cxa_vec_* routines of the C++ runtime for a unit built with -fno-exceptions: nothing can throw, so there is nothing to destroy
// on the way, and the program needs no libstdc++ for an array of objects (gcc writes such loops in line). The front end puts the
// IR of those that a unit calls into it (ir_vec_routines in be/nfcxx_ir.c), from be/nfcxx_vec_rt.h, which
// scripts/gen-vec-rt.rb writes from this file. A size that overflows asks the allocation function for all of memory, as gcc's does.
typedef unsigned long size_t;
typedef void (*F)(void *);              // a constructor or a destructor
typedef void (*C)(void *, void *);      // a copy constructor
typedef void *(*A)(size_t);
typedef void (*D)(void *);
typedef void (*D3)(void *, size_t);
void *operator new[](size_t);
void operator delete[](void *);
extern "C" {
inline __attribute__((used)) void __nfcxx_vec_ctor(void *a, size_t n, size_t size, F c, F) {
  char *p = (char *)a;
  if (c) for (; n; n--, p += size) c(p);
}
inline __attribute__((used)) void __nfcxx_vec_cctor(void *a, void *b, size_t n, size_t size, C c, F) {
  char *p = (char *)a, *q = (char *)b;
  if (c) for (; n; n--, p += size, q += size) c(p, q);
}
inline __attribute__((used)) void __nfcxx_vec_dtor(void *a, size_t n, size_t size, F d) {
  char *p = (char *)a + n * size;
  if (d) for (; n; n--) d(p -= size);
}
inline __attribute__((used)) void *__nfcxx_vec_new2(size_t n, size_t size, size_t pad, F c, F d, A alloc, D) {
  size_t all = size && n > (~(size_t)0 - pad) / size ? ~(size_t)0 : n * size + pad;
  char *p = (char *)alloc(all);
  if (!p) return p;
  if (pad) {
    p += pad;
    ((size_t *)p)[-1] = n;
  }
  __nfcxx_vec_ctor(p, n, size, c, d);
  return p;
}
inline __attribute__((used)) void *__nfcxx_vec_new3(size_t n, size_t size, size_t pad, F c, F d, A alloc, D3) {
  return __nfcxx_vec_new2(n, size, pad, c, d, alloc, 0);
}
inline __attribute__((used)) void *__nfcxx_vec_new(size_t n, size_t size, size_t pad, F c, F d) {
  return __nfcxx_vec_new2(n, size, pad, c, d, &operator new[], 0);
}
inline __attribute__((used)) void __nfcxx_vec_delete2(void *a, size_t size, size_t pad, F d, D dealloc) {
  char *p = (char *)a;
  if (!p) return;
  if (pad) {
    __nfcxx_vec_dtor(p, ((size_t *)p)[-1], size, d);
    p -= pad;
  }
  dealloc(p);
}
inline __attribute__((used)) void __nfcxx_vec_delete3(void *a, size_t size, size_t pad, F d, D3 dealloc) {
  char *p = (char *)a;
  size_t n = 0;
  if (!p) return;
  if (pad) {
    n = ((size_t *)p)[-1];
    __nfcxx_vec_dtor(p, n, size, d);
    p -= pad;
  }
  dealloc(p, n * size + pad);
}
inline __attribute__((used)) void __nfcxx_vec_delete(void *a, size_t size, size_t pad, F d) {
  __nfcxx_vec_delete2(a, size, pad, d, &operator delete[]);
}
}
