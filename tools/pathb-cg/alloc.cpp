// alloc.h. The blocks are in pages of 64 KB of one address range, each for one size, which the first word of the page says: so delete finds it.
#include "alloc.h"

// (a program that these files are linked into keeps its own new and delete: PATHB_KEEP_NEW. A 32-bit one has not the addresses)
#if defined PATHB_KEEP_NEW || __SIZEOF_POINTER__ < 8
cg::Heap::Heap() : outer(false) {}
cg::Heap::~Heap() {}
#else

#include <sys/mman.h>

#include <atomic>
#include <cstdint>
#include <cstdlib>
#include <mutex>
#include <new>

namespace {

constexpr size_t Page = 1 << 16, Range = (size_t)1 << 34, Largest = 1 << 13;
constexpr int Classes = 36;
struct Block {
  Block *next;
};
struct Lists {
  Block *free[Classes] = {};
  char *at[Classes] = {}, *end[Classes] = {};
  Lists *next = nullptr;
};

// 16, 32, ..., 256, then four sizes for each power of two
inline int classof(size_t n) {
  if (n <= 256) return n ? (int)((n - 1) >> 4) : 0;
  const int b = 63 - __builtin_clzll(n - 1);
  return 16 + (b - 8) * 4 + (int)((n - 1) >> (b - 2) & 3);
}
inline size_t sizeofclass(int c) { return c < 16 ? (size_t)(c + 1) << 4 : (size_t)(5 + (c - 16) % 4) << (6 + (c - 16) / 4); }

__thread Lists *mine __attribute__((tls_model("initial-exec")));
std::mutex lock;      // of the lists that no thread has
Lists *spare;
std::atomic<char *> range{nullptr}, unused{nullptr};

char *page() {
  char *r = range.load(std::memory_order_acquire);
  if (!r) {
    static std::once_flag once;
    std::call_once(once, [] {
      void *p = mmap(nullptr, Range + Page, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
      if (p == MAP_FAILED) return;   // (malloc's then)
      char *q = (char *)(((uintptr_t)p + Page - 1) & ~(uintptr_t)(Page - 1));
      unused.store(q);
      range.store(q, std::memory_order_release);
    });
    if (!(r = range.load())) return nullptr;
  }
  char *p = unused.fetch_add(Page);
  return p < r + Range ? p : (unused.store(r + Range), nullptr);
}

__attribute__((noinline)) void *slow(size_t n) {
  if (Lists *l = mine; l && n <= Largest) {
    const int c = classof(n);
    const size_t size = sizeofclass(c);
    if ((size_t)(l->end[c] - l->at[c]) < size) {
      char *p = page();
      if (p) *(int *)p = c, l->at[c] = p + 16, l->end[c] = p + Page;
    }
    if ((size_t)(l->end[c] - l->at[c]) >= size) {
      void *p = l->at[c];
      l->at[c] += size;
      return p;
    }
  }
  for (;;) {
    if (void *p = malloc(n ? n : 1)) return p;
    std::new_handler h = std::get_new_handler();
    if (!h) throw std::bad_alloc();
    h();
  }
}

inline void *get(size_t n) {
  if (Lists *l = mine; __builtin_expect(l && n <= Largest, 1)) {
    Block *&f = l->free[classof(n)];
    if (Block *b = f) {
      f = b->next;
      return b;
    }
  }
  return slow(n);
}

inline void put(void *p) {
  if ((uintptr_t)p - (uintptr_t)range.load(std::memory_order_relaxed) >= Range || !range.load(std::memory_order_relaxed)) return free(p);
  const int c = *(int *)((uintptr_t)p & ~(uintptr_t)(Page - 1));
  Block *b = (Block *)p;
  if (Lists *l = mine) {
    b->next = l->free[c], l->free[c] = b;
    return;
  }
  std::lock_guard<std::mutex> g(lock);   // (after the Heap: rare)
  if (spare) b->next = spare->free[c], spare->free[c] = b;
}

}  // namespace

namespace cg {

Heap::Heap() : outer(!mine) {
  if (!outer) return;
  {
    std::lock_guard<std::mutex> g(lock);
    if (spare) {
      mine = spare, spare = spare->next;
      return;
    }
  }
  if (void *p = malloc(sizeof(Lists))) mine = new (p) Lists;
}
Heap::~Heap() {
  if (!outer || !mine) return;
  std::lock_guard<std::mutex> g(lock);
  mine->next = spare, spare = mine, mine = nullptr;
}

}  // namespace cg

void *operator new(size_t n) { return get(n); }
void *operator new[](size_t n) { return get(n); }
void *operator new(size_t n, const std::nothrow_t &) noexcept {
  try {
    return get(n);
  } catch (...) {
    return nullptr;
  }
}
void operator delete(void *p) noexcept { put(p); }
void operator delete[](void *p) noexcept { put(p); }
void operator delete(void *p, size_t) noexcept { put(p); }
void operator delete[](void *p, size_t) noexcept { put(p); }
void operator delete(void *p, const std::nothrow_t &) noexcept { put(p); }
#endif
