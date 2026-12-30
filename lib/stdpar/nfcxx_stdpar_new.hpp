// The program's large `new` allocations in CUDA managed memory, as nvc++ -stdpar=gpu does (docs/notes/stdpar.md). A GPU with HMM
// reads ordinary heap memory too, but across the bus at every access: its pages stay in host memory, also after a prefetch
// (RTX 5050, driver 620.70: 45 ms against 0.8 ms for an axpy of 10^7 doubles). Managed pages move to the side that uses them.
// Included by one generated file per object; the definitions are weak, so that a program of several objects has one.
// NFCXX_STDPAR_MANAGED=0: every allocation from malloc.
#ifndef NFCXX_STDPAR_NEW_HPP
#define NFCXX_STDPAR_NEW_HPP
#include "nfcxx_stdpar.hpp"
#include <map>
#include <new>

namespace nfcxx_stdpar {
namespace heap {
inline constexpr std::size_t threshold = 64 * 1024;  // smaller ones stay with malloc
inline constexpr std::size_t keep = 1ull << 30;      // freed blocks kept for reuse (an allocation costs much more than malloc)

struct state {
  std::mutex lock;
  std::unordered_map<void *, std::size_t> used;
  std::multimap<std::size_t, void *> spare;
  std::size_t spare_bytes = 0;
};
inline state &the_state() {
  static state *s = new (std::malloc(sizeof(state))) state();  // never destroyed: deletes run until the very end
  return *s;
}
inline thread_local bool busy = false;  // an allocation that the driver or this code makes itself

#ifdef __NFCXX_STDPAR_CPU__
// A DSP's kernels read only the host memory that the DSP has a copy of: the large allocations are such memory. On this
// processor the kernels read everything, and malloc serves.
inline void *allocate(std::size_t bytes) {
  if (bytes < threshold || busy || !rt::enabled()) return nullptr;
  static const bool off = [] {
    const char *v = std::getenv("NFCXX_STDPAR_MANAGED");
    return v && std::strcmp(v, "0") == 0;
  }();
  if (off) return nullptr;
  busy = true;
  rt::load_images();
  void *p = rt::mirror_alloc(bytes);
  busy = false;
  return p;
}
inline bool release(void *p) {
  // such memory is at one of the DSP's addresses, which have 32 bits, and starts a page
  if (!p || (reinterpret_cast<std::size_t>(p) & 4095) || (reinterpret_cast<std::size_t>(p) >> 32) || busy) return false;
  busy = true;
  const bool ours = rt::mirror_free(p) != 0;
  busy = false;
  return ours;
}
#else
inline void *allocate(std::size_t bytes) {
  if (bytes < threshold || busy) return nullptr;
  static const bool off = [] {
    const char *v = std::getenv("NFCXX_STDPAR_MANAGED");
    return v && std::strcmp(v, "0") == 0;
  }();
  if (off) return nullptr;
  busy = true;
  void *p = nullptr;
  rt::driver &d = rt::the_driver();
  if (d.ok) {
    const std::size_t size = (bytes + 4095) & ~std::size_t(4095);
    state &s = the_state();
    std::lock_guard<std::mutex> guard(s.lock);
    const auto hit = s.spare.find(size);
    if (hit != s.spare.end()) {
      p = hit->second;
      s.spare.erase(hit);
      s.spare_bytes -= size;
    } else if (d.set_current(d.context) || d.alloc_managed(&p, size, 1 /* global */)) {
      p = nullptr;  // malloc serves it
    }
    if (p) s.used.emplace(p, size);
  }
  busy = false;
  return p;
}

inline bool release(void *p) {
  // managed blocks start a page, which malloc's do not
  if (!p || (reinterpret_cast<std::size_t>(p) & 4095) || busy) return false;
  busy = true;
  bool ours = false;
  {
    state &s = the_state();
    std::lock_guard<std::mutex> guard(s.lock);
    const auto it = s.used.find(p);
    if (it != s.used.end()) {
      ours = true;
      if (s.spare_bytes + it->second <= keep) {
        s.spare.emplace(it->second, p);
        s.spare_bytes += it->second;
      } else {
        rt::driver &d = rt::the_driver();
        d.set_current(d.context);
        d.free_mem(p);
      }
      s.used.erase(it);
    }
  }
  busy = false;
  return ours;
}
#endif
}  // namespace heap
}  // namespace nfcxx_stdpar

__attribute__((weak)) void *operator new(std::size_t bytes) {
  if (void *p = nfcxx_stdpar::heap::allocate(bytes)) return p;
  for (;;) {
    if (void *p = std::malloc(bytes ? bytes : 1)) return p;
    const std::new_handler h = std::get_new_handler();
    if (!h) throw std::bad_alloc();
    h();
  }
}
__attribute__((weak)) void *operator new(std::size_t bytes, std::align_val_t align) {
  const std::size_t a = static_cast<std::size_t>(align);
  if (a <= 4096)
    if (void *p = nfcxx_stdpar::heap::allocate(bytes)) return p;
  for (;;) {
    if (void *p = std::aligned_alloc(a, ((bytes ? bytes : 1) + a - 1) & ~(a - 1))) return p;
    const std::new_handler h = std::get_new_handler();
    if (!h) throw std::bad_alloc();
    h();
  }
}
__attribute__((weak)) void operator delete(void *p) noexcept {
  if (!nfcxx_stdpar::heap::release(p)) std::free(p);
}
__attribute__((weak)) void operator delete(void *p, std::align_val_t) noexcept {
  if (!nfcxx_stdpar::heap::release(p)) std::free(p);
}
#endif
