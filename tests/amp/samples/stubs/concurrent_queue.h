// Stand-in for MSVC's <concurrent_queue.h> (docs/notes/amp-handoff.md)
#pragma once
#include <deque>
#include <ppl.h>
namespace Concurrency {
template <class T> class concurrent_queue {
  std::deque<T> q_;
 public:
  void push(const T &v) { q_.push_back(v); }
  bool try_pop(T &v) { if (q_.empty()) return false; v = q_.front(); q_.pop_front(); return true; }
  bool empty() const { return q_.empty(); }
  size_t unsafe_size() const { return q_.size(); }
};
}
