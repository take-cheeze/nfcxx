// The collector of nfcast-nix (docs/notes/nfcast-nix.md, "Memory and threads"): mark and sweep, for a State that asked for it with collectAfter().
//
// Memory is in chunks of 4 MB, in blocks of 16 KB, and a block holds slots of one size and one kind. What an object refers to is told by the kind of
// its block and never by what refers to it, so a value that is half written, or a word on the stack that only looks like a pointer, is harmless: at
// worst something lives longer. The heap is traced exactly; the C++ stacks of the evaluation, the registers and the memory of GcAlloc are searched for
// anything that points into an object. Slots are not freed one by one: a slot without a mark is free, and allocation goes from gap to gap.
#include <pthread.h>
#include <sys/mman.h>
#ifdef __EDG__
#include <ucontext.h>
#endif

#include <algorithm>

#include "nfcast_nix_impl.hpp"

#if defined(__SANITIZE_ADDRESS__)
#define NFCAST_NIX_ASAN 1
#elif defined(__has_feature)
#if __has_feature(address_sanitizer)
#define NFCAST_NIX_ASAN 1
#endif
#endif
#ifdef NFCAST_NIX_ASAN
#include <sanitizer/asan_interface.h>
#define UNCHECKED __attribute__((no_sanitize_address, noinline))
#else
#define ASAN_POISON_MEMORY_REGION(p, n) ((void)(p), (void)(n))
#define ASAN_UNPOISON_MEMORY_REGION(p, n) ((void)(p), (void)(n))
#define UNCHECKED __attribute__((noinline))
#endif

namespace nfcast::nix {
namespace {
constexpr size_t blockSize = (size_t)16 << 10, chunkSize = (size_t)4 << 20, blocksPerChunk = chunkSize / blockSize, mostSmall = 4096;
constexpr size_t classes = 32, kinds = 6;

struct Block {
  uint32_t size;    // of a slot; 0: the block is free, or belongs to the object that begins BACK blocks before it
  uint32_t inv;     // offset * inv >> 32 is the slot
  uint32_t slots;
  uint16_t back;
  MemKind kind;
  bool clean;       // a free one: is all zero
  uint64_t marks[blockSize / 16 / 64];
};
struct Chunk {
  size_t bytes;     // of the mapping; more than chunkSize: one object, whose block is the first
  size_t object;    // its size, for that
  Block b[blocksPerChunk];
};
constexpr size_t firstBlock = (sizeof(Chunk) + blockSize - 1) / blockSize;

size_t classOf(size_t n) {   // of N bytes, a multiple of 16 up to mostSmall
  if (n <= 256) return (n + 15) / 16 - 1;
  const int top = 63 - __builtin_clzll((unsigned long long)(n - 1));   // four steps for each power of two
  return 16 + (size_t)(top - 8) * 4 + ((n - 1) >> (top - 2) & 3);
}
size_t classSize(size_t c) { return c < 16 ? (c + 1) * 16 : (4 + (c - 16) % 4 + 1) << (6 + (c - 16) / 4); }

// what is searched beside this thread's stack: those of the threads that wait for it in onEvalStack()
thread_local const StackPart *waiting = nullptr;
thread_local std::pair<char *, char *> jobStack{nullptr, nullptr};
thread_local bool onJob = false;
const std::pair<char *, char *> &stackHere() { return onJob ? jobStack : threadStack(); }
}  // namespace

struct Heap {
  State &st;
  size_t step, limit, fresh = 0, live = 0;   // fresh: given out since the last collection
  uint64_t allocations = 0;
  bool busy = false;
  std::vector<Chunk *> chunks;
  std::vector<std::pair<uintptr_t, Chunk *>> table;   // which chunk is at an address: open hashing by address / chunkSize
  uintptr_t low = ~(uintptr_t)0, high = 0;
  std::vector<std::pair<char *, Block *>> todo;       // marked, but not what they refer to
  struct Cursor {
    char *at = nullptr, *end = nullptr;               // a gap: zero, and free
    Block *b = nullptr;
    uint32_t next = 0;                                // the slot after the gap
    std::vector<Block *> partial;                     // blocks with gaps
  } cur[kinds][classes];
  std::vector<Block *> freeBlocks;                    // the next one last
  bool sorted = false;                                // from the highest address to the lowest

  Heap(State &s, size_t n) : st(s), step(n), limit(n) {}
  ~Heap() {
    for (Chunk *c : chunks) {
      ASAN_UNPOISON_MEMORY_REGION(c, c->bytes);
      munmap(c, c->bytes);
    }
  }
  static Chunk *chunkOf(const Block *b) { return (Chunk *)((uintptr_t)b & ~(uintptr_t)(chunkSize - 1)); }
  static char *dataOf(const Block *b) {
    Chunk *c = chunkOf(b);
    return (char *)c + (size_t)(b - c->b) * blockSize;
  }

  // --- chunks ---
  void enter(uintptr_t key, Chunk *c) {
    for (size_t i = (key * 0x9E3779B1u) & (table.size() - 1);; i = (i + 1) & (table.size() - 1))
      if (!table[i].second) return void(table[i] = {key, c});
  }
  void index() {
    size_t n = 0, m = 64;
    for (Chunk *c : chunks) n += c->bytes / chunkSize;
    while (m < 2 * n) m *= 2;
    table.assign(m, {0, nullptr});
    low = ~(uintptr_t)0, high = 0;
    for (Chunk *c : chunks) {
      for (size_t i = 0; i < c->bytes / chunkSize; i++) enter((uintptr_t)c / chunkSize + i, c);
      low = std::min(low, (uintptr_t)c), high = std::max(high, (uintptr_t)c + c->bytes);
    }
  }
  Chunk *find(uintptr_t p) const {
    if (p < low || p >= high) return nullptr;
    const uintptr_t key = p / chunkSize;
    for (size_t i = (key * 0x9E3779B1u) & (table.size() - 1); table[i].second; i = (i + 1) & (table.size() - 1))
      if (table[i].first == key) return table[i].second;
    return nullptr;
  }
  Chunk *newChunk(size_t bytes) {
    char *m = (char *)mmap(nullptr, bytes + chunkSize, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
    if (m == MAP_FAILED) throw Error("out of memory");
    char *c = (char *)(((uintptr_t)m + chunkSize - 1) & ~(uintptr_t)(chunkSize - 1));
    if (c > m) munmap(m, (size_t)(c - m));
    if (c + bytes < m + bytes + chunkSize) munmap(c + bytes, (size_t)(m + chunkSize - c));
    auto *r = (Chunk *)c;
    r->bytes = bytes;
    chunks.push_back(r);
    index();
    return r;
  }

  // --- allocation ---
  Block *freeBlock() {
    if (freeBlocks.empty()) {
      Chunk *c = newChunk(chunkSize);
      for (size_t i = blocksPerChunk; i-- > firstBlock;) c->b[i].clean = true, freeBlocks.push_back(&c->b[i]);
      sorted = true;
    }
    Block *b = freeBlocks.back();
    freeBlocks.pop_back();
    return b;
  }
  static void setUp(Block *b, size_t size, uint32_t slots, MemKind k) {
    b->size = (uint32_t)size, b->slots = slots, b->kind = k, b->back = 0;
    b->inv = (uint32_t)(((uint64_t)1 << 32) / size + 1);
    memset(b->marks, 0, sizeof b->marks);
  }
  bool gap(Cursor &c) {   // the next one in its block
    Block &b = *c.b;
    uint32_t i = c.next;
    auto run = [&](bool marked) {   // from I to where that ends
      while (i < b.slots) {
        const uint64_t w = (marked ? ~b.marks[i / 64] : b.marks[i / 64]) >> i % 64;
        if (w) return void(i = std::min(b.slots, i + (uint32_t)__builtin_ctzll(w)));
        i = (i / 64 + 1) * 64;
      }
      i = b.slots;
    };
    run(true);
    if (i >= b.slots) return false;
    const uint32_t from = i;
    run(false);
    c.next = i;
    char *d = dataOf(&b);
    c.at = d + (size_t)from * b.size, c.end = d + (size_t)i * b.size;
    if (!b.clean) {
      ASAN_UNPOISON_MEMORY_REGION(c.at, (size_t)(c.end - c.at));
      memset(c.at, 0, (size_t)(c.end - c.at));
    }
    ASAN_POISON_MEMORY_REGION(c.at, (size_t)(c.end - c.at));
    fresh += (size_t)(c.end - c.at);
    return true;
  }
  void *alloc(size_t n, MemKind k) {
    if (st.stress && ++allocations % st.stress == 0) collect();
    if (n > mostSmall) return large(n, k);
    const size_t cl = classOf(n), size = classSize(cl);
    Cursor &c = cur[k][cl];
    if (c.at == c.end) [[unlikely]] {
      if (!c.b || !gap(c)) {
        if (fresh >= limit) collect();   // which leaves no cursor in a block
        do {
          if (!c.partial.empty()) c.b = c.partial.back(), c.partial.pop_back();
          else setUp(c.b = freeBlock(), size, (uint32_t)(blockSize / size), k);
          c.next = 0;
        } while (!gap(c));
      }
    }
    char *r = c.at;
    c.at += size;
    ASAN_UNPOISON_MEMORY_REGION(r, n);
    return r;
  }
  // An object of its own blocks. It gets its mark at once, as nothing looks for gaps there, and the next collection takes it back
  void *large(size_t n, MemKind k) {
    if (fresh >= limit) collect();
    const size_t want = (n + blockSize - 1) / blockSize;
    fresh += n;
    if (want > blocksPerChunk - firstBlock) {
      Chunk *c = newChunk((firstBlock * blockSize + n + chunkSize - 1) & ~(chunkSize - 1));
      c->object = n;
      c->b[firstBlock].kind = k, c->b[firstBlock].slots = 1, c->b[firstBlock].marks[0] = 1;
      return (char *)c + firstBlock * blockSize;
    }
    for (int again = 0;; again++) {
      if (!sorted) std::sort(freeBlocks.begin(), freeBlocks.end(), std::greater<>()), sorted = true;
      for (size_t i = freeBlocks.size(), have = 0; i-- > 0;) {
        have = have && freeBlocks[i] == freeBlocks[i + 1] + 1 ? have + 1 : 1;
        if (have < want) continue;
        Block *b = freeBlocks[i] - (want - 1);
        freeBlocks.erase(freeBlocks.begin() + (ptrdiff_t)i, freeBlocks.begin() + (ptrdiff_t)(i + want));
        for (size_t j = 0; j < want; j++) {
          char *d = dataOf(b + j);
          ASAN_UNPOISON_MEMORY_REGION(d, blockSize);
          if (!b[j].clean) memset(d, 0, blockSize);
          b[j].size = 0, b[j].back = (uint16_t)j, b[j].clean = false;
        }
        setUp(b, n, 1, k);
        b->marks[0] = 1;
        ASAN_POISON_MEMORY_REGION(dataOf(b) + n, want * blockSize - n);
        return dataOf(b);
      }
      if (again) throw Error("out of memory");
      Chunk *c = newChunk(chunkSize);
      for (size_t i = firstBlock; i < blocksPerChunk; i++) c->b[i].clean = true, freeBlocks.push_back(&c->b[i]);
      sorted = false;
    }
  }

  // --- marking ---
  // the block and the slot that P points into, and where the slot begins
  Block *slotOf(uintptr_t p, uint32_t &slot, char *&data) const {
    Chunk *c = find(p);
    if (!c) return nullptr;
    const size_t off = p - (uintptr_t)c;
    if (off < firstBlock * blockSize) return nullptr;
    if (c->bytes > chunkSize) {
      slot = 0, data = (char *)c + firstBlock * blockSize;
      return off - firstBlock * blockSize < c->object ? &c->b[firstBlock] : nullptr;
    }
    Block *b = &c->b[off / blockSize];
    if (b->back) b -= b->back;
    if (!b->size) return nullptr;
    char *d = (char *)c + (size_t)(b - c->b) * blockSize;
    const size_t in = (size_t)((char *)p - d);
    slot = b->slots == 1 ? (in < b->size ? 0 : 1) : (uint32_t)(in * (uint64_t)b->inv >> 32);
    data = d + (size_t)slot * b->size;
    return slot < b->slots ? b : nullptr;
  }
  void mark(uintptr_t p) {
    uint32_t i;
    char *d;
    Block *b = slotOf(p, i, d);
    if (!b) return;
    uint64_t &w = b->marks[i / 64], bit = (uint64_t)1 << i % 64;
    if (w & bit) return;
    w |= bit;
    if (b->kind != memBytes) todo.push_back({d, b});
  }
  void mark(const void *p) { mark((uintptr_t)p); }
  UNCHECKED void value(const Value v) {   // a copy: the slot may be a free one
    switch (v.tag()) {
      case tThunk: case tLambda: case tString: case tPath: case tAttrs: case tList: return mark(v.p);   // its expression is not in this memory
      case tApp: case tPrimOpApp: return mark(v.left()), mark(v.p);
      default: return;
    }
  }
  UNCHECKED void words(const char *from, const char *to) {   // anything that may be a pointer, or a Value's first word
    for (auto *p = (const uintptr_t *)from; (const char *)(p + 1) <= to; p++) {
      if (*p >= low && *p < high) mark(*p);
      if constexpr (auxShift < 32)
        if (const uintptr_t q = *p >> auxShift; q >= low && q < high) mark(q);
    }
  }
  static size_t sizeOf(const Block *b) { return b->size ? b->size : chunkOf(b)->object; }
  UNCHECKED void drain() {
    while (!todo.empty()) {
      auto [d, b] = todo.back();
      todo.pop_back();
      const size_t size = sizeOf(b);
      switch (b->kind) {
        case memValue: value(*(const Value *)d); break;
        case memStr: mark(((const StrData *)d)->ctx); break;
        case memAttrs: {
          auto *a = (const Attrs *)d;
          const size_t n = std::min((size_t)a->n, (size - sizeof(Attrs)) / sizeof(Attr));
          for (size_t i = 0; i < n; i++) mark(a->a[i].v);
          break;
        }
        case memPointers:
          for (auto *p = (const uintptr_t *)d, *e = p + size / sizeof *p; p < e; p++)
            if (*p) mark(*p);
          break;
        default: words(d, d + size);
      }
    }
  }

  // --- a collection ---
  UNCHECKED void stacks(char *base) {
    words((const char *)__builtin_frame_address(0), base);
    for (const StackPart *p = waiting; p; p = p->up) words(p->from, p->to);
  }
  bool collect() {
    if (busy) return false;
    const auto [from, to] = stackHere();
    char *here = (char *)__builtin_frame_address(0);
    if (here < from || here >= to) return limit = fresh + step, false;   // a coroutine's stack: nobody knows where it ends
    busy = true;
    struct Done {
      bool &b;
      ~Done() { b = false; }
    } done{busy};
    for (auto &ks : cur)
      for (Cursor &c : ks) c.at = c.end = nullptr, c.b = nullptr, c.partial.clear();
    freeBlocks.clear();
    for (Chunk *c : chunks)
      for (size_t i = firstBlock; i < blocksPerChunk; i++) memset(c->b[i].marks, 0, sizeof c->b[i].marks);
    mark(st.builtins), mark(st.env);
    for (auto &[path, v] : st.files) mark(v);
    for (Root *r = st.roots; r; r = r->next) mark(r->v);
    for (DebugFrame *f = st.debugTop; f; f = f->up) mark(f->env);
    drain();
    spilled([&] { stacks(to); });
    drain();
    st.host.marked();
    sweep();
    st.collections++;
    return true;
  }
  void sweep() {
    live = 0;
    size_t keep = 0, gone = 0;
    for (Chunk *c : chunks) {
      size_t used = 0;
      if (c->bytes > chunkSize) used = c->b[firstBlock].marks[0] ? c->object : 0;
      else
        for (size_t i = firstBlock; i < blocksPerChunk; i++) {
          Block &b = c->b[i];
          if (!b.size) continue;   // free, or cleared with the first of its object
          uint32_t n = 0;
          for (uint32_t w = 0; w * 64 < b.slots; w++) n += (uint32_t)__builtin_popcountll(b.marks[w]);
          const size_t len = b.slots == 1 && b.size > mostSmall ? (b.size + blockSize - 1) / blockSize : 1;
          b.clean = false;
          if (!n) {
            ASAN_POISON_MEMORY_REGION(dataOf(&b), len * blockSize);
            for (size_t j = 0; j < len; j++) c->b[i + j].size = 0, c->b[i + j].back = 0, c->b[i + j].clean = false;
          } else {
            used += (size_t)n * b.size;
#ifdef NFCAST_NIX_ASAN
            for (uint32_t s = 0; s < b.slots; s++)
              if (!(b.marks[s / 64] >> s % 64 & 1)) ASAN_POISON_MEMORY_REGION(dataOf(&b) + (size_t)s * b.size, b.size);
#endif
            if (len == 1 && b.size <= mostSmall && n < b.slots) cur[b.kind][classOf(b.size)].partial.push_back(&b);
          }
        }
      live += used;
      if (used) chunks[keep++] = c;
      else {
        ASAN_UNPOISON_MEMORY_REGION(c, c->bytes);
        munmap(c, c->bytes), gone++;
      }
    }
    chunks.resize(keep);
    if (gone) index();
    fresh = 0;
    limit = std::max(step, live);
    // free blocks: enough of them for the time until the next collection stay as they are, the others give their memory back
    size_t spare = 0;
    sorted = false;
    for (size_t k = 0; k < chunks.size(); k++) {
      Chunk *c = chunks[k];
      if (c->bytes > chunkSize) continue;
      for (size_t i = blocksPerChunk; i-- > firstBlock;) {
        Block &b = c->b[i];
        if (b.size || b.back) continue;
        freeBlocks.push_back(&b);
        if (b.clean) continue;
        if ((spare += blockSize) > limit) b.clean = madvise(dataOf(&b), blockSize, MADV_DONTNEED) == 0;
      }
    }
  }
};

// --- stacks ---
// Calls F while the registers that it must not change are in this frame, where a search finds them
UNCHECKED void spilled(const std::function<void()> &f) {
#ifdef __EDG__
  ucontext_t regs;
  getcontext(&regs);
#else
  __builtin_unwind_init();
#endif
  f();
  asm volatile("" : : : "memory");   // not a tail call
}
UNCHECKED static void withPart(const std::function<void(const StackPart *)> &f) {
  const auto [from, to] = stackHere();
  char *here = (char *)__builtin_frame_address(0);
  StackPart p{here, here >= from && here < to ? to : nullptr, waiting};
  f(&p);
  asm volatile("" : : : "memory");
}
void withStack(const std::function<void(const StackPart *)> &f) {
  spilled([&] { withPart(f); });
}
void useStack(const StackPart *up, char *from, char *to) {
  waiting = up, onJob = true;
  if (up->to) jobStack = {from, to};   // else no address is in it, and nothing is collected
}

// --- what the rest uses ---
void *heapAlloc(Heap &h, size_t n, MemKind k) { return h.alloc(n, k); }
void *heapAny(Heap *h, size_t n) { return h->alloc((n + 15) & ~(size_t)15, memAny); }
void State::collectAfter(size_t bytes) {
  if (heap) return void((heap->step = bytes, heap->limit = std::max(bytes, heap->live)));
  if (!chunks.empty()) throw Error("the collector has to be started before anything is evaluated");
  heap = new Heap(*this, bytes);
}
bool State::collect() { return heap && heap->collect(); }
size_t State::liveBytes() const { return heap ? heap->live : 0; }
bool State::alive(const void *p) const {
  uint32_t i;
  char *d;
  const Block *b = heap ? heap->slotOf((uintptr_t)p, i, d) : nullptr;
  return !b || b->marks[i / 64] >> i % 64 & 1;
}
void State::endHeap() { delete heap; }

void Root::link() {
  if (s || !interp) return;
  s = interp, next = s->roots, before = &s->roots;
  if (next) next->before = &next;
  s->roots = this;
}
void Root::unlink() {
  if (!s) return;
  *before = next;
  if (next) next->before = before;
  s = nullptr;
}

}  // namespace nfcast::nix
