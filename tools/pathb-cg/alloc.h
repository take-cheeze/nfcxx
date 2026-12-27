// The memory of this code's new and delete (alloc.cpp): lists of free blocks by size, without locks, for the thread that has a Heap. The
// optimizer and the register allocator make and drop many small vectors: with malloc they took a quarter of the time.
#pragma once
#include <cstddef>

namespace cg {

// The thread's blocks come from a set of lists while one of these lives (they may nest). A set goes to the next one that asks.
struct Heap {
  Heap();
  ~Heap();
  Heap(const Heap &) = delete;
  Heap &operator=(const Heap &) = delete;
  bool outer;
  static bool on_exit(void (*fn)());
};

}  // namespace cg
