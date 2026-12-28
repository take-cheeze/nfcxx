// Stand-in for MSVC's <ppl.h>, on one thread: enough for the CPU reference code of the C++ AMP book's samples
#pragma once
#include <mutex>
#include <numeric>
namespace Concurrency {
template <class I, class T, class F> T parallel_reduce(I first, I last, const T &init, const F &f) {
  return std::accumulate(first, last, init, f);
}
template <class I, class T, class F, class R> T parallel_reduce(I first, I last, const T &init, const F &f, const R &) {
  return f(first, last, init);
}
class critical_section {
  std::mutex m_;
 public:
  void lock() { m_.lock(); }
  void unlock() { m_.unlock(); }
  class scoped_lock {
    critical_section &c_;
   public:
    scoped_lock(critical_section &c) : c_(c) { c_.lock(); }
    ~scoped_lock() { c_.unlock(); }
  };
};
template <class I, class F> void parallel_for(I first, I last, const F &f) { for (I i = first; i < last; ++i) f(i); }
template <class I, class F> void parallel_for(I first, I last, I step, const F &f) { for (I i = first; i < last; i += step) f(i); }
template <class It, class F> void parallel_for_each(It first, It last, const F &f) { for (; first != last; ++first) f(*first); }
template <class T> class combinable {
  T v_{};
 public:
  T &local() { return v_; }
  template <class F> T combine(const F &) { return v_; }
};
}
