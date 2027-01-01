// std::execution::par_unseq on an NVIDIA GPU (docs/notes/stdpar.md). scripts/stdpar-build.rb includes this first in both of its
// passes over a source file: the host pass, where the parallel algorithms below launch a kernel, and the device pass
// (__NFCXX_STDPAR_DEVICE__), where the same calls only name the kernel's instance, which makes it one of the image's kernels.
// Both passes must see the same code: the host finds an instance by the closure type's name.
//
// Every algorithm is a loop over indices in one kernel template, __nfcxx_range_kernel<F>. A call runs on the host instead (same
// results) when there is no GPU that can read ordinary memory, when NFCXX_STDPAR=0, when an iterator is not random access, or when
// the functor cannot be copied as bytes. NFCXX_STDPAR_TRACE=1 says where each call ran.
#ifndef NFCXX_STDPAR_HPP
#define NFCXX_STDPAR_HPP
#include <algorithm>
#include <cstddef>
#include <cstdlib>
#include <execution>
#include <functional>
#include <iterator>
#include <memory>
#include <new>
#include <numeric>
#include <type_traits>

// nvc++ -stdpar takes these in ordinary C++ (OpenFOAM writes them on its offloaded lambdas)
#ifndef __host__
#define __host__
#endif
#ifndef __device__
#define __device__
#endif

#ifdef __NFCXX_STDPAR_DEVICE__
extern "C" unsigned __nfcxx_tid_x(void);
extern "C" unsigned __nfcxx_ctaid_x(void);
extern "C" unsigned __nfcxx_ntid_x(void);
extern "C" unsigned __nfcxx_nctaid_x(void);
extern "C" void __nfcxx_syncthreads(void);
#else
#include <cfenv>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cxxabi.h>
#include <dlfcn.h>
#include <mutex>
#include <string>
#include <typeinfo>
#include <unordered_map>
#include <vector>
#endif

namespace nfcxx_stdpar {

#ifdef __NFCXX_STDPAR_DEVICE__

template <class F> void __nfcxx_range_kernel(F f, std::size_t n) {
#ifdef __NFCXX_STDPAR_CPU__
  // On a processor a block is one thread with a piece of the range, so that its loop is over neighbours.
  const std::size_t pieces = __nfcxx_nctaid_x(), piece = (n + pieces - 1) / pieces, begin = __nfcxx_ctaid_x() * piece;
  const std::size_t end = begin + piece < n ? begin + piece : n;
  // (a copy of the body that nothing else points to: the C compiler keeps its members in registers over the loop's stores)
  const F g = f;
  for (std::size_t i = begin; i < end; i++) g(i);
#else
  const std::size_t step = (std::size_t)__nfcxx_nctaid_x() * __nfcxx_ntid_x();
  for (std::size_t i = (std::size_t)__nfcxx_ctaid_x() * __nfcxx_ntid_x() + __nfcxx_tid_x(); i < n; i += step) f(i);
#endif
}

template <class F> inline bool launch_gpu(F, std::size_t, std::size_t = 0) {
  void (*volatile kernel)(F, std::size_t) = &__nfcxx_range_kernel<F>;
  (void)kernel;
  return true;
}
template <class F> inline void launch(F f, std::size_t n) { launch_gpu(f, n); }
// the partial results of a reduction
inline void *scratch(std::size_t) { return nullptr; }

#else

// The device images of the program's translation units (the build script's generated files register them).
struct image {
  const char *ptx;
  const char *const *names;  // the kernels' entry names (mangled)
  int count;
  image *next;
  void *module;
  // of a DSP's image: for each kernel the number of pointers in its loop body and their offsets (what the build read from the
  // device code), or null where it found nothing and the host's own guess serves (add_words)
  const int *const *words;
  // and for each kernel what else the build read: in the low byte the step in bytes of the addresses that the kernel reads from
  // memory (8, or less where a packed struct holds one; 0: it makes addresses from numbers), 0x100: it stores addresses, 0x200: it calls
  // through a pointer
  const int *flags;
};
inline image *images = nullptr;
struct image_registrar {
  explicit image_registrar(image *i) { i->next = images, images = i; }
};

#ifdef __NFCXX_STDPAR_CPU__
// A processor that is no GPU: this one or a Hexagon DSP (scripts/stdpar-build.rb --target=cpu or hexagon). The image is the
// one of CUDA source for that target, and the program is linked with its runtime (build/libnfcxx_cudart_cpu.so,
// docs/notes/cuda-cpu.md): these are its functions, under names that do not meet a CUDA header's.
namespace rt {
extern "C" {
int load_image(void **lib, const void *image, void *, void *, unsigned, void *, void *, unsigned) __asm__("cudaLibraryLoadData");
int get_kernel(void **kernel, void *lib, const char *name) __asm__("cudaLibraryGetKernel");
// Host memory that a DSP has a copy of at the same address (null where the kernels read the host's memory themselves), and a
// launch of `blocks` blocks of one thread with the body f: 0, or 1 when the loop is the host's (no DSP, or f points to host
// memory that the DSP has no copy of). `words` are the offsets in f of what may be a pointer; `flags` are the image's.
void *mirror_alloc(std::size_t bytes) __asm__("nfcxx_cpu_mirror_alloc");
int mirror_free(void *p) __asm__("nfcxx_cpu_mirror_free");
int mirror_launch(const void *kernel, unsigned blocks, void *f, std::size_t size, std::size_t n, const unsigned *words, std::size_t count,
                  unsigned flags) __asm__("nfcxx_cpu_mirror_launch2");
}

inline bool trace() {
  static const bool on = std::getenv("NFCXX_STDPAR_TRACE") != nullptr;
  return on;
}
inline bool enabled() {
  static const bool on = [] {
    const char *want = std::getenv("NFCXX_STDPAR");
    return !(want && std::strcmp(want, "0") == 0);
  }();
  return on;
}
inline void die(const char *what, int code) {
  std::fprintf(stderr, "nfcxx stdpar: %s (error %d)\n", what, code);
  std::abort();
}
inline std::string demangle(const char *name) {
  int status = 0;
  char *s = abi::__cxa_demangle(name, nullptr, nullptr, &status);
  std::string r = status == 0 && s ? s : name;
  std::free(s);
  return r;
}
// The images are loaded together, before the first use of the device: a DSP's program is all of them.
inline void load_images() {
  static std::once_flag once;
  std::call_once(once, [] {
    for (image *im = images; im; im = im->next)
      if (int err = load_image(&im->module, im->ptx, nullptr, nullptr, 0, nullptr, nullptr, 0)) die("the device image does not load", err);
  });
}
// A kernel of the registered images.
struct entry {
  image *im;
  int index;
  void *kernel;
};
inline entry *find_kernel(const char *type) {
  static std::mutex lock;
  std::lock_guard<std::mutex> guard(lock);
  static std::unordered_map<std::string, entry> index;
  static image *indexed = nullptr;
  for (image *im = images; im != indexed; im = im->next)
    for (int i = 0; i < im->count; i++) index.emplace(demangle(im->names[i]), entry{im, i, nullptr});
  indexed = images;
  const std::string t = demangle(type);
  const auto hit = index.find("void nfcxx_stdpar::__nfcxx_range_kernel<" + t + (t.back() == '>' ? " " : "") + ">(" + t + ", unsigned long)");
  if (hit == index.end()) return nullptr;
  entry &e = hit->second;
  if (!e.kernel) {
    load_images();
    if (!e.im->module) die("a device image that was registered after the first use of the device", 0);
    if (int err = get_kernel(&e.kernel, e.im->module, e.im->names[e.index])) die("the device image has no such entry", err);
  }
  return &e;
}
}  // namespace rt

// The 8-byte words of a loop body that may hold a pointer, as offsets from `base`. A DSP reads only the host memory it has a copy
// of, so a body with a pointer to other memory stays on the host, and bytes that are no pointer must not look like one: the
// bodies below name their members, an empty member (a lambda without captures, std::plus) and a number have none, and of
// any other class (a lambda with captures) every word counts, its padding too.
template <class M, class = void> struct has_words : std::false_type {};
template <class M> struct has_words<M, std::void_t<decltype(&M::template words<std::vector<unsigned>>)>> : std::true_type {};
template <class M> inline void add_words(std::vector<unsigned> &w, const void *base, const M &m) {
  if constexpr (std::is_empty_v<M> || std::is_arithmetic_v<M> || std::is_enum_v<M> || sizeof(M) < 8) {
    (void)w, (void)base, (void)m;
  } else if constexpr (has_words<M>::value) {
    m.words(w, base);
  } else {
    const std::size_t at = static_cast<std::size_t>(reinterpret_cast<const char *>(&m) - static_cast<const char *>(base));
    for (std::size_t o = (at + 7) / 8 * 8; o + 8 <= at + sizeof(M); o += 8) w.push_back(static_cast<unsigned>(o));
  }
}

// The kernel of f over n indices, as `pieces` blocks of one thread (0: a block for each 1024 indices, at most 64).
template <class F> inline bool launch_gpu(F f, std::size_t n, std::size_t pieces = 0) {
  if constexpr (std::is_trivially_copyable_v<F>) {
    static rt::entry *const e = rt::enabled() ? rt::find_kernel(typeid(F).name()) : nullptr;
    if (e) {
      if (pieces == 0) pieces = std::min<std::size_t>((n + 1023) / 1024, 64);
      static const std::vector<unsigned> words = [&] {
        std::vector<unsigned> w;
        add_words(w, &f, f);
        return w;
      }();
      const int *known = e->im->words ? e->im->words[e->index] : nullptr;
      const unsigned flags = e->im->flags ? (unsigned)e->im->flags[e->index] : 8u | 0x100u;
      const int st = known ? rt::mirror_launch(e->kernel, (unsigned)pieces, &f, sizeof f, n, reinterpret_cast<const unsigned *>(known + 1), (std::size_t)known[0], flags)
                           : rt::mirror_launch(e->kernel, (unsigned)pieces, &f, sizeof f, n, words.data(), words.size(), flags);
      if (st == 0) {
        if (rt::trace()) std::fprintf(stderr, "nfcxx stdpar: device, %zu indices\n", n);
        return true;
      }
      if (st != 1) rt::die("a kernel failed", st);
    }
  }
  return false;
}

template <class F> inline void launch(F f, std::size_t n) {
  if (n == 0 || launch_gpu(f, n)) return;
  if (rt::trace()) std::fprintf(stderr, "nfcxx stdpar: host, %zu indices\n", n);
  for (std::size_t i = 0; i < n; i++) f(i);
}

// Memory for a reduction's partial results, which the device writes and the host reads.
inline void *scratch(std::size_t bytes) {
  static thread_local void *p = nullptr;
  static thread_local std::size_t size = 0, mirrored = 0;
  if (bytes <= size) return p;
  if (p) mirrored ? (void)rt::mirror_free(p) : std::free(p);
  p = nullptr;
  if (rt::enabled()) {
    rt::load_images();
    p = rt::mirror_alloc(bytes);
  }
  mirrored = p != nullptr;
  if (!p) p = std::malloc(bytes);
  size = bytes;
  return p;
}

#else   // an NVIDIA GPU

namespace rt {
// The CUDA driver API, loaded when first used.
struct driver {
  int (*init)(unsigned);
  int (*device_get)(int *, int);
  int (*attribute)(int *, int, int);
  int (*retain)(void **, int);
  int (*set_current)(void *);
  int (*load)(void **, const void *, unsigned, int *, void **);
  int (*function)(void **, void *, const char *);
  int (*launch)(void *, unsigned, unsigned, unsigned, unsigned, unsigned, unsigned, unsigned, void *, void **, void **);
  int (*sync)(void);
  int (*alloc_managed)(void **, std::size_t, unsigned);
  int (*free_mem)(void *);
  int (*alloc_host)(void **, std::size_t, unsigned);
  int (*free_host)(void *);
  void *context = nullptr;
  bool ok = false;
};

inline bool trace() {
  static const bool on = std::getenv("NFCXX_STDPAR_TRACE") != nullptr;
  return on;
}

inline void die(const char *what, int code) {
  std::fprintf(stderr, "nfcxx stdpar: %s (CUDA error %d)\n", what, code);
  std::abort();
}

inline driver open_driver() {
  driver d;
  const char *want = std::getenv("NFCXX_STDPAR");
  if (want && std::strcmp(want, "0") == 0) return d;
  void *lib = dlopen("libcuda.so.1", RTLD_NOW);
  if (!lib) return d;
  const auto get = [&](auto &fn, const char *name) {
    fn = reinterpret_cast<std::remove_reference_t<decltype(fn)>>(dlsym(lib, name));
    return fn != nullptr;
  };
  if (!(get(d.init, "cuInit") && get(d.device_get, "cuDeviceGet") && get(d.attribute, "cuDeviceGetAttribute") &&
        get(d.retain, "cuDevicePrimaryCtxRetain") && get(d.set_current, "cuCtxSetCurrent") && get(d.load, "cuModuleLoadDataEx") &&
        get(d.function, "cuModuleGetFunction") && get(d.launch, "cuLaunchKernel") && get(d.sync, "cuCtxSynchronize") &&
        get(d.alloc_managed, "cuMemAllocManaged") && get(d.free_mem, "cuMemFree_v2") &&
        get(d.alloc_host, "cuMemHostAlloc") && get(d.free_host, "cuMemFreeHost")))
    return d;
  int dev = 0, pageable = 0;
  // 88: CU_DEVICE_ATTRIBUTE_PAGEABLE_MEMORY_ACCESS (HMM or ATS): the kernels read the host's heap and stacks
  if (d.init(0) || d.device_get(&dev, 0) || d.attribute(&pageable, 88, dev) || !pageable || d.retain(&d.context, dev)) return d;
  d.ok = true;
  return d;
}

inline driver &the_driver() {
  static driver d = open_driver();
  return d;
}

inline std::string demangle(const char *name) {
  int status = 0;
  char *s = abi::__cxa_demangle(name, nullptr, nullptr, &status);
  std::string r = status == 0 && s ? s : name;
  std::free(s);
  return r;
}

// Where each kernel of the registered images is, by demangled entry name. The names are demangled once per image: a large
// program has thousands, and a pass over all of them at each new kernel costs tens of milliseconds.
struct entry {
  image *im;
  const char *name;
};
inline const entry *find_entry(const std::string &want) {
  static std::unordered_map<std::string, entry> index;
  static image *indexed = nullptr;  // images are prepended: those from here on are in the index
  for (image *im = images; im != indexed; im = im->next)
    for (int i = 0; i < im->count; i++) index.emplace(demangle(im->names[i]), entry{im, im->names[i]});
  indexed = images;
  const auto hit = index.find(want);
  return hit == index.end() ? nullptr : &hit->second;
}

// The kernel of closure type `type` (typeid(F).name()), in whichever image has it; null when none has. launch_gpu keeps the
// answer for each closure type.
inline void *find_kernel(const char *type) {
  static std::mutex lock;
  std::lock_guard<std::mutex> guard(lock);
  // The driver compiles the image with floating-point operations that may trap, when the program has enabled the traps.
  struct hold {
    std::fenv_t env;
    hold() { std::feholdexcept(&env); }
    ~hold() { std::fesetenv(&env); }
  } no_traps;
  driver &d = the_driver();
  const std::string t = demangle(type);
  const std::string want = "void nfcxx_stdpar::__nfcxx_range_kernel<" + t + (t.back() == '>' ? " " : "") + ">(" + t + ", unsigned long)";
  const entry *hit = find_entry(want);
  if (!hit) return nullptr;  // not lowered (the build said why), or an object built without the device pass
  image *im = hit->im;
  if (int e = d.set_current(d.context)) die("cuCtxSetCurrent", e);
  if (!im->module) {
    static char log[8192];
    int options[2] = {5 /* CU_JIT_ERROR_LOG_BUFFER */, 6 /* its size */};
    void *values[2] = {log, reinterpret_cast<void *>(sizeof log)};
    const int e = d.load(&im->module, im->ptx, 2, options, values);
    if (e) {
      std::fprintf(stderr, "%s\n", log);
      die("the device image does not load", e);
    }
  }
  void *fn = nullptr;
  if (int e = d.function(&fn, im->module, hit->name)) die("the device image has no such entry", e);
  return fn;
}
}  // namespace rt

template <class F> inline bool launch_gpu(F f, std::size_t n, std::size_t = 0) {
  if constexpr (std::is_trivially_copyable_v<F>) {
    rt::driver &d = rt::the_driver();
    static void *const kernel = d.ok ? rt::find_kernel(typeid(F).name()) : nullptr;
    if (kernel) {
      if (int e = d.set_current(d.context)) rt::die("cuCtxSetCurrent", e);
      const std::size_t blocks = std::min<std::size_t>((n + 255) / 256, 256);
      void *args[2] = {static_cast<void *>(&f), static_cast<void *>(&n)};
      if (int e = d.launch(kernel, (unsigned)blocks, 1, 1, 256, 1, 1, 0, nullptr, args, nullptr)) rt::die("cuLaunchKernel", e);
      if (int e = d.sync()) rt::die("a kernel failed", e);
      if (rt::trace()) std::fprintf(stderr, "nfcxx stdpar: gpu, %zu indices\n", n);
      return true;
    }
  }
  return false;
}

template <class F> inline void launch(F f, std::size_t n) {
  if (n == 0 || launch_gpu(f, n)) return;
  if (rt::trace()) std::fprintf(stderr, "nfcxx stdpar: host, %zu indices\n", n);
  for (std::size_t i = 0; i < n; i++) f(i);
}

// Memory for a reduction's partial results: pinned host memory, which the kernel writes across the bus. Managed or pageable
// pages would move, or fault, at each call.
inline void *scratch(std::size_t bytes) {
  struct buffer {
    void *p = nullptr;
    std::size_t size = 0;
    bool pinned = false;
  };
  static thread_local buffer b;
  if (bytes <= b.size) return b.p;
  rt::driver &d = rt::the_driver();
  if (d.ok)
    if (int e = d.set_current(d.context)) rt::die("cuCtxSetCurrent", e);
  if (b.p) b.pinned ? (void)d.free_host(b.p) : std::free(b.p);
  b.pinned = d.ok;
  if (d.ok) {
    if (int e = d.alloc_host(&b.p, bytes, 2 /* device map */)) rt::die("cuMemHostAlloc", e);
  } else {
    b.p = std::malloc(bytes);
  }
  b.size = bytes;
  return b.p;
}

#endif  // an NVIDIA GPU
#endif  // host

#ifdef __NFCXX_STDPAR_DEVICE__
}  // namespace nfcxx_stdpar
// The integer abs the emitter has no instruction for, under the C library's names (std::abs calls these).
extern "C" {
int abs(int x) noexcept { return x < 0 ? -x : x; }
long labs(long x) noexcept { return x < 0 ? -x : x; }
long long llabs(long long x) noexcept { return x < 0 ? -x : x; }
}
namespace nfcxx_stdpar {
#endif

template <class It>
inline constexpr bool random_access = std::is_base_of_v<std::random_access_iterator_tag, typename std::iterator_traits<It>::iterator_category>;

// The loop bodies: named, so that the two passes give each instance one name. Their members are mutable: the standard lets an
// algorithm's function objects and iterators have non-const operators.
template <class It, class F> struct each_body {
  mutable It first; mutable F f;
#if defined(__NFCXX_STDPAR_CPU__) && !defined(__NFCXX_STDPAR_DEVICE__)
  template <class W> void words(W &w, const void *base) const { nfcxx_stdpar::add_words(w, base, first); nfcxx_stdpar::add_words(w, base, f); }
#endif
  void operator()(std::size_t i) const { f(first[i]); }
};
template <class It, class Out, class Op> struct map_body {
  mutable It first; mutable Out out; mutable Op op;
#if defined(__NFCXX_STDPAR_CPU__) && !defined(__NFCXX_STDPAR_DEVICE__)
  template <class W> void words(W &w, const void *base) const { nfcxx_stdpar::add_words(w, base, first); nfcxx_stdpar::add_words(w, base, out); nfcxx_stdpar::add_words(w, base, op); }
#endif
  void operator()(std::size_t i) const { out[i] = op(first[i]); }
};
template <class It1, class It2, class Out, class Op> struct zip_body {
  mutable It1 a; mutable It2 b; mutable Out out; mutable Op op;
#if defined(__NFCXX_STDPAR_CPU__) && !defined(__NFCXX_STDPAR_DEVICE__)
  template <class W> void words(W &w, const void *base) const { nfcxx_stdpar::add_words(w, base, a); nfcxx_stdpar::add_words(w, base, b); nfcxx_stdpar::add_words(w, base, out); nfcxx_stdpar::add_words(w, base, op); }
#endif
  void operator()(std::size_t i) const { out[i] = op(a[i], b[i]); }
};
template <class A, class B> inline bool same_iterator(const A &a, const B &b) {
  if constexpr (std::is_same_v<A, B>) return a == b;
  else return (void)a, (void)b, false;
}
#ifdef __NFCXX_STDPAR_CPU__
// A transform whose output is one of its inputs, with that range named once: a C compiler vectorizes a loop over ranges only
// when it sees that they are apart, which it cannot of two names for one range.
template <class Out, class Op> struct map_self_body {
  mutable Out out; mutable Op op;
#ifndef __NFCXX_STDPAR_DEVICE__
  template <class W> void words(W &w, const void *base) const { nfcxx_stdpar::add_words(w, base, out); nfcxx_stdpar::add_words(w, base, op); }
#endif
  void operator()(std::size_t i) const { out[i] = op(out[i]); }
};
template <class It, class Out, class Op, bool First> struct zip_self_body {  // First: the output is the first input
  mutable It other; mutable Out out; mutable Op op;
#ifndef __NFCXX_STDPAR_DEVICE__
  template <class W> void words(W &w, const void *base) const {
    nfcxx_stdpar::add_words(w, base, other); nfcxx_stdpar::add_words(w, base, out); nfcxx_stdpar::add_words(w, base, op);
  }
#endif
  void operator()(std::size_t i) const { out[i] = First ? op(out[i], other[i]) : op(other[i], out[i]); }
};
#endif
template <class It, class T> struct fill_body {
  mutable It first; T value;
#if defined(__NFCXX_STDPAR_CPU__) && !defined(__NFCXX_STDPAR_DEVICE__)
  template <class W> void words(W &w, const void *base) const { nfcxx_stdpar::add_words(w, base, first); nfcxx_stdpar::add_words(w, base, value); }
#endif
  void operator()(std::size_t i) const { first[i] = value; }
};
template <class It, class Out> struct copy_body {
  mutable It first; mutable Out out;
#if defined(__NFCXX_STDPAR_CPU__) && !defined(__NFCXX_STDPAR_DEVICE__)
  template <class W> void words(W &w, const void *base) const { nfcxx_stdpar::add_words(w, base, first); nfcxx_stdpar::add_words(w, base, out); }
#endif
  void operator()(std::size_t i) const { out[i] = first[i]; }
};
// Thread t of `lanes` (whole blocks of 256, so every thread of a block is here) reduces the elements t, t + lanes, ...; the
// block then combines its threads' results in shared memory, and its first thread writes the one result the host reads.
template <class T, class Get, class Op> struct reduce_body {
  mutable Get get; mutable Op op; T *part; std::size_t lanes, n;
#if defined(__NFCXX_STDPAR_CPU__) && !defined(__NFCXX_STDPAR_DEVICE__)
  template <class W> void words(W &w, const void *base) const { nfcxx_stdpar::add_words(w, base, get); nfcxx_stdpar::add_words(w, base, op); nfcxx_stdpar::add_words(w, base, part); }
#endif
  void operator()(std::size_t t) const {
#if defined(__NFCXX_STDPAR_DEVICE__) && defined(__NFCXX_STDPAR_CPU__)
    // lanes pieces of the range, each a block's: piece t gives part[t]
    const std::size_t piece = (n + lanes - 1) / lanes, begin = t * piece, end = begin + piece < n ? begin + piece : n;
    if (begin < n) {
      T acc = get(begin);
      for (std::size_t i = begin + 1; i < end; i++) acc = op(acc, get(i));
      part[t] = acc;
    }
#elif defined(__NFCXX_STDPAR_DEVICE__)
    alignas(T) static unsigned char nfcxx_block_partials[256 * sizeof(T)];  // __shared__
    T *shared = reinterpret_cast<T *>(nfcxx_block_partials);
    const unsigned tid = __nfcxx_tid_x();
    if (t < n) {
      T acc = get(t);
      for (std::size_t i = t + lanes; i < n; i += lanes) acc = op(acc, get(i));
      shared[tid] = acc;
    }
    // the threads with an element are the first ones of the block
    for (unsigned s = 1; s < 256; s *= 2) {
      __nfcxx_syncthreads();
      if (tid % (2 * s) == 0 && t + s < n) shared[tid] = op(shared[tid], shared[tid + s]);
    }
    if (tid == 0 && t < n) part[t / 256] = shared[0];
#else
    (void)t;
#endif
  }
};
template <class It, class U> struct get_one {
  mutable It first; mutable U u;
#if defined(__NFCXX_STDPAR_CPU__) && !defined(__NFCXX_STDPAR_DEVICE__)
  template <class W> void words(W &w, const void *base) const { nfcxx_stdpar::add_words(w, base, first); nfcxx_stdpar::add_words(w, base, u); }
#endif
  auto operator()(std::size_t i) const { return u(first[i]); }
};
template <class It1, class It2, class B> struct get_two {
  mutable It1 a; mutable It2 b; mutable B bin;
#if defined(__NFCXX_STDPAR_CPU__) && !defined(__NFCXX_STDPAR_DEVICE__)
  template <class W> void words(W &w, const void *base) const { nfcxx_stdpar::add_words(w, base, a); nfcxx_stdpar::add_words(w, base, b); nfcxx_stdpar::add_words(w, base, bin); }
#endif
  auto operator()(std::size_t i) const { return bin(a[i], b[i]); }
};
struct same {
  template <class X> X operator()(const X &x) const { return x; }
};

template <class T, class Get, class Op> T reduce_indices(std::size_t n, T init, Get get, Op op) {
  static_assert(std::is_trivially_copyable_v<T>, "nfcxx stdpar: a reduction's type must be trivially copyable");
  if (n == 0) return init;
  static_assert(sizeof(T) <= 128, "nfcxx stdpar: a reduction's type is at most 128 bytes");
#ifdef __NFCXX_STDPAR_CPU__
  // as many pieces as the launch has blocks (launch_gpu), each with one partial result, in the range's order
  const std::size_t lanes = (n + 1023) / 1024 < 64 ? (n + 1023) / 1024 : 64;
  T *part = static_cast<T *>(scratch(lanes * sizeof(T)));
  const std::size_t parts = (n + (n + lanes - 1) / lanes - 1) / ((n + lanes - 1) / lanes), pieces = lanes;
#else
  const std::size_t lanes = ((n < 16384 ? n : 16384) + 255) / 256 * 256;
  T *part = static_cast<T *>(scratch(lanes / 256 * sizeof(T)));
  const std::size_t parts = ((n < lanes ? n : lanes) + 255) / 256, pieces = 0;
#endif
  if (launch_gpu(reduce_body<T, Get, Op>{get, op, part, lanes, n}, lanes, pieces)) {
#ifndef __NFCXX_STDPAR_DEVICE__
    for (std::size_t k = 0; k < parts; k++) init = op(init, part[k]);
#else
    (void)parts;
#endif
    return init;
  }
#ifndef __NFCXX_STDPAR_DEVICE__
  if (rt::trace()) std::fprintf(stderr, "nfcxx stdpar: host, %zu indices\n", n);
  for (std::size_t i = 0; i < n; i++) init = op(init, get(i));
#endif
  return init;
}

// ---- the algorithms that are a loop or a reduction over indices ----
template <class It, class P> struct count_get {
  mutable It first; mutable P pred;
  std::ptrdiff_t operator()(std::size_t i) const { return pred(first[i]) ? 1 : 0; }
};
// the first index with the property, or `none`
template <class It, class P> struct where_get {
  mutable It first; mutable P pred; std::size_t none;
  std::size_t operator()(std::size_t i) const { return pred(first[i]) ? i : none; }
};
template <class It1, class It2, class P> struct differ_get {   // where two ranges differ
  mutable It1 a; mutable It2 b; mutable P pred; std::size_t none;
  std::size_t operator()(std::size_t i) const { return pred(a[i], b[i]) ? none : i; }
};
template <class It, class C> struct unsorted_get {   // where element i + 1 is before element i
  mutable It first; mutable C comp; std::size_t none;
  std::size_t operator()(std::size_t i) const { return comp(first[i + 1], first[i]) ? i + 1 : none; }
};
struct least {
  std::size_t operator()(std::size_t a, std::size_t b) const { return a < b ? a : b; }
};
struct index_get {
  std::size_t operator()(std::size_t i) const { return i; }
};
// the index of the smallest element (Max: of the largest), the first of equal ones
template <class It, class C, bool Max> struct extreme_op {
  mutable It first; mutable C comp;
  std::size_t operator()(std::size_t a, std::size_t b) const {
    const bool ab = Max ? comp(first[b], first[a]) : comp(first[a], first[b]), ba = Max ? comp(first[a], first[b]) : comp(first[b], first[a]);
    return ab ? a : ba ? b : a < b ? a : b;
  }
};
// (Last: of equal ones the last, as minmax_element gives its largest)
template <class It, class C, bool Max> struct extreme_last_op {
  mutable It first; mutable C comp;
  std::size_t operator()(std::size_t a, std::size_t b) const {
    const bool ab = Max ? comp(first[b], first[a]) : comp(first[a], first[b]), ba = Max ? comp(first[a], first[b]) : comp(first[b], first[a]);
    return ab ? a : ba ? b : a > b ? a : b;
  }
};
template <class It, class P> struct adjacent_get {   // where element i and the next one are a pair
  mutable It first; mutable P pred; std::size_t none;
  std::size_t operator()(std::size_t i) const { return pred(first[i], first[i + 1]) ? i : none; }
};
template <class T> struct equals {
  T value;
  template <class X> bool operator()(const X &x) const { return x == value; }
};
template <class C> struct neither {   // neither is before the other
  mutable C comp;
  template <class X, class Y> bool operator()(const X &x, const Y &y) const { return !comp(x, y) && !comp(y, x); }
};
template <class P> struct negate {
  mutable P pred;
  template <class X> bool operator()(const X &x) const { return !pred(x); }
};
template <class It, class P, class T> struct replace_body {
  mutable It first; mutable P pred; T value;
  void operator()(std::size_t i) const { if (pred(first[i])) first[i] = value; }
};
template <class It, class Out, class P, class T> struct replace_copy_body {
  mutable It first; mutable Out out; mutable P pred; T value;
  void operator()(std::size_t i) const { if (pred(first[i])) out[i] = value; else out[i] = first[i]; }
};
template <class It1, class It2> struct swap_body {
  mutable It1 a; mutable It2 b;
  void operator()(std::size_t i) const { auto t = a[i]; a[i] = b[i]; b[i] = t; }
};
template <class It> struct reverse_body {
  mutable It first; std::size_t n;
  void operator()(std::size_t i) const { auto t = first[i]; first[i] = first[n - 1 - i]; first[n - 1 - i] = t; }
};
template <class It, class Out> struct reverse_copy_body {
  mutable It first; mutable Out out; std::size_t n;
  void operator()(std::size_t i) const { out[i] = first[n - 1 - i]; }
};
template <class It, class Out, class Op> struct difference_body {
  mutable It first; mutable Out out; mutable Op op;
  void operator()(std::size_t i) const { if (i) out[i] = op(first[i], first[i - 1]); else out[i] = first[i]; }
};

// ---- tasks: a body that is called once for each of a few pieces of a range, each a loop of its own ----
// As many tasks as the device runs at once has no use for more: 64 blocks of a thread on a processor, a block's 256 on a GPU.
inline std::size_t task_count(std::size_t n, std::size_t least_each) {
#ifdef __NFCXX_STDPAR_CPU__
  const std::size_t most = 64;
#else
  const std::size_t most = 256;
#endif
  std::size_t tasks = 1;
  while (tasks < most && n / (2 * tasks) >= least_each) tasks *= 2;
  return tasks;
}
template <class F> inline bool launch_tasks(F f, std::size_t tasks) {
  if (launch_gpu(f, tasks, tasks)) return true;
#ifndef __NFCXX_STDPAR_DEVICE__
  if (rt::trace()) std::fprintf(stderr, "nfcxx stdpar: host, %zu tasks\n", tasks);
  for (std::size_t k = 0; k < tasks; k++) f(k);
#endif
  return false;
}

// A scan in two launches: each piece's total, then (after the host has combined the totals before each piece into part[])
// each piece's results from what is before it.
template <class It, class Out, class T, class Op, class U> struct scan_body {
  mutable It first; mutable Out out; mutable Op op; mutable U u; T *part;
  std::size_t n, len;
  bool totals, inclusive, has_init;
  void operator()(std::size_t k) const {
    const std::size_t begin = k * len, end = begin + len < n ? begin + len : n;
    if (begin >= n) return;
    if (totals) {
      T acc = u(first[begin]);
      for (std::size_t i = begin + 1; i < end; i++) acc = op(acc, u(first[i]));
      part[k] = acc;
    } else if (inclusive) {
      std::size_t i = begin;
      T acc = k == 0 && !has_init ? T(u(first[i++])) : part[k];
      if (i > begin) out[begin] = acc;
      for (; i < end; i++) { acc = op(acc, u(first[i])); out[i] = acc; }
    } else {
      T acc = part[k];
      for (std::size_t i = begin; i < end; i++) { T v = u(first[i]); out[i] = acc; acc = op(acc, v); }
    }
  }
};
template <class It, class Out, class T, class Op, class U>
Out scan_indices(It first, Out out, std::size_t n, T init, Op op, U u, bool inclusive, bool has_init) {
  static_assert(std::is_trivially_copyable_v<T>, "nfcxx stdpar: a scan's type must be trivially copyable");
  if (n == 0) return out;
  const std::size_t tasks = task_count(n, 2048), len = (n + tasks - 1) / tasks;
  T *part = static_cast<T *>(scratch(tasks * sizeof(T)));
  scan_body<It, Out, T, Op, U> body{first, out, op, u, part, n, len, true, inclusive, has_init};
  if (tasks > 1) launch_tasks(body, tasks);
#ifndef __NFCXX_STDPAR_DEVICE__
  // part[k]: what is before piece k
  T acc = init;
  for (std::size_t k = 0; k < tasks && k * len < n; k++) {
    const T total = tasks > 1 ? part[k] : init;
    part[k] = acc;
    acc = k == 0 && !has_init ? total : op(acc, total);
  }
#else
  (void)init;
#endif
  body.totals = false;
  launch_tasks(body, tasks);
  return out + n;
}

template <class T, class It> struct copy_back_body {
  T *t; mutable It a;
  void operator()(std::size_t i) const { a[i] = t[i]; }
};
// The elements that are kept, in their order, in two launches: each piece's count, then (after the host has added the counts
// before each piece into at[]) each piece's elements to their places. Those that are not kept go to `rest`, where Rest is set.
template <class It, class P> struct keep_if {
  mutable It first; mutable P pred;
  bool operator()(std::size_t i) const { return pred(first[i]) ? true : false; }
};
template <class It, class P> struct keep_if_not {
  mutable It first; mutable P pred;
  bool operator()(std::size_t i) const { return pred(first[i]) ? false : true; }
};
template <class It, class P> struct keep_first_of_run {   // not equal to the element before
  mutable It first; mutable P pred;
  bool operator()(std::size_t i) const { return i == 0 || !pred(first[i - 1], first[i]); }
};
template <class It, class Out, class Out2, class Keep, bool Rest> struct compact_body {
  mutable It first; mutable Out out; mutable Out2 rest; mutable Keep keep; std::size_t *at;
  std::size_t n, len;
  bool count;
  void operator()(std::size_t k) const {
    const std::size_t begin = k * len, end = begin + len < n ? begin + len : n;
    if (begin >= n) return;
    if (count) {
      std::size_t c = 0;
      for (std::size_t i = begin; i < end; i++) c += keep(i) ? 1 : 0;
      at[k] = c;
    } else {
      std::size_t o = at[k], r = begin - o;
      for (std::size_t i = begin; i < end; i++) {
        if (keep(i)) out[o++] = first[i];
        else if (Rest) rest[r++] = first[i];
      }
    }
  }
};
// how many are kept
template <class It, class Out, class Out2, class Keep, bool Rest>
std::size_t compact_indices(It first, Out out, Out2 rest, std::size_t n, Keep keep) {
  if (n == 0) return 0;
  const std::size_t tasks = task_count(n, 2048), len = (n + tasks - 1) / tasks;
  std::size_t *at = static_cast<std::size_t *>(scratch(tasks * sizeof(std::size_t)));
  compact_body<It, Out, Out2, Keep, Rest> body{first, out, rest, keep, at, n, len, true};
  launch_tasks(body, tasks);
  std::size_t total = 0;
#ifndef __NFCXX_STDPAR_DEVICE__
  for (std::size_t k = 0; k < tasks && k * len < n; k++) {
    const std::size_t c = at[k];
    at[k] = total;
    total += c;
  }
#endif
  body.count = false;
  launch_tasks(body, tasks);
  return total;
}
// the same in place, through a second array: the kept ones first, then (Rest) the others
template <class It, class Keep, bool Rest> std::size_t compact_in_place(It first, std::size_t n, Keep keep) {
  using T = typename std::iterator_traits<It>::value_type;
  const std::align_val_t al{alignof(T) > 64 ? alignof(T) : 64};
  T *t = static_cast<T *>(::operator new(n * sizeof(T), al));
  // (the others follow the kept ones: their place is known once the kept ones are counted, so they go to the same array's
  // end part through a pointer that the second launch gets)
  const std::size_t tasks = task_count(n, 2048), len = (n + tasks - 1) / tasks;
  std::size_t *at = static_cast<std::size_t *>(scratch(tasks * sizeof(std::size_t)));
  compact_body<It, T *, T *, Keep, Rest> body{first, t, t, keep, at, n, len, true};
  launch_tasks(body, tasks);
  std::size_t total = 0;
#ifndef __NFCXX_STDPAR_DEVICE__
  for (std::size_t k = 0; k < tasks && k * len < n; k++) {
    const std::size_t c = at[k];
    at[k] = total;
    total += c;
  }
#endif
  body.count = false;
  body.rest = t + total;
  launch_tasks(body, tasks);
  launch(copy_back_body<T, It>{t, first}, Rest ? n : total);
  ::operator delete(t, al);
  return total;
}

// Two sorted ranges into one, cut into tasks as a sort's merges are.
template <class A, class B, class C> inline std::size_t merge_cut2(A &a, std::size_t na, B &b, std::size_t nb, std::size_t k, C &comp) {
  std::size_t lo = k > nb ? k - nb : 0, hi = k < na ? k : na;
  while (lo < hi) {
    const std::size_t i = lo + (hi - lo) / 2, j = k - i;
    if (!comp(b[j - 1], a[i])) lo = i + 1;
    else hi = i;
  }
  return lo;
}
template <class It1, class It2, class Out, class C> struct merge_body {
  mutable It1 a; mutable It2 b; mutable Out out; mutable C comp;
  std::size_t na, nb, len;
  void operator()(std::size_t k) const {
    const std::size_t n = na + nb, begin = k * len, end = begin + len < n ? begin + len : n;
    if (begin >= n) return;
    std::size_t i = merge_cut2(a, na, b, nb, begin, comp), j = begin - i, o = begin;
    const std::size_t ie = merge_cut2(a, na, b, nb, end, comp), je = end - ie;
    while (i < ie && j < je) {
      if (comp(b[j], a[i])) out[o++] = b[j++];
      else out[o++] = a[i++];
    }
    while (i < ie) out[o++] = a[i++];
    while (j < je) out[o++] = b[j++];
  }
};

// ---- searches for a sequence, and the tests of a heap ----
template <class It, class It2, class P> struct match_get {   // where the sequence s begins
  mutable It first; mutable It2 s; mutable P pred; std::size_t m, none;
  std::size_t operator()(std::size_t i) const {
    for (std::size_t j = 0; j < m; j++) if (!pred(first[i + j], s[j])) return none;
    return i;
  }
};
template <class It, class It2, class P> struct last_match_get {   // the same, one more than the index (0: not here), for the last one
  mutable It first; mutable It2 s; mutable P pred; std::size_t m;
  std::size_t operator()(std::size_t i) const {
    for (std::size_t j = 0; j < m; j++) if (!pred(first[i + j], s[j])) return 0;
    return i + 1;
  }
};
struct greatest {
  std::size_t operator()(std::size_t a, std::size_t b) const { return a > b ? a : b; }
};
template <class It, class T, class P> struct run_get {   // where m elements in a row match the value
  mutable It first; T value; mutable P pred; std::size_t m, none;
  std::size_t operator()(std::size_t i) const {
    for (std::size_t j = 0; j < m; j++) if (!pred(first[i + j], value)) return none;
    return i;
  }
};
template <class It, class It2, class P> struct any_of_get {   // where an element matches one of s
  mutable It first; mutable It2 s; mutable P pred; std::size_t m, none;
  std::size_t operator()(std::size_t i) const {
    for (std::size_t j = 0; j < m; j++) if (pred(first[i], s[j])) return i;
    return none;
  }
};
template <class It, class C> struct not_heap_get {   // where element i + 1 is above its parent
  mutable It first; mutable C comp; std::size_t none;
  std::size_t operator()(std::size_t i) const { return comp(first[i / 2], first[i + 1]) ? i + 1 : none; }
};
template <class It, class Out> struct rotate_copy_body {
  mutable It first; mutable Out out; std::size_t mid, n;
  void operator()(std::size_t i) const { out[i] = first[i + mid < n ? i + mid : i + mid - n]; }
};

// ---- the set operations on sorted ranges ----
template <class A, class V, class C> inline std::size_t lower_of(A &a, std::size_t n, const V &v, C &comp) {
  std::size_t lo = 0, hi = n;
  while (lo < hi) {
    const std::size_t mid = lo + (hi - lo) / 2;
    if (comp(a[mid], v)) lo = mid + 1;
    else hi = mid;
  }
  return lo;
}
// Element i of a has r equal ones before it in a. In: it is kept when b has more than r equal ones (the intersection); otherwise
// when b has not (the difference). b's element r after its first one that is not before a[i] is an equal one or a later one.
template <class It, class It2, class C, bool In> struct set_keep {
  mutable It a; mutable It2 b; mutable C comp; std::size_t nb;
  bool operator()(std::size_t i) const {
    const std::size_t r = i - lower_of(a, i, a[i], comp), at = lower_of(b, nb, a[i], comp) + r;
    const bool more = at < nb && !comp(a[i], b[at]);
    return In ? more : !more;
  }
};
template <class Keep> struct not_kept_get {
  mutable Keep keep; std::size_t none;
  std::size_t operator()(std::size_t i) const { return keep(i) ? none : i; }
};
template <class T> inline T *temporary(std::size_t n) {
  return static_cast<T *>(::operator new((n ? n : 1) * sizeof(T), std::align_val_t(alignof(T) > 64 ? alignof(T) : 64)));
}
template <class T> inline void release(T *t) { ::operator delete(t, std::align_val_t(alignof(T) > 64 ? alignof(T) : 64)); }
template <class It1, class It2, class Out, class C> inline void merge_indices(It1 a, std::size_t na, It2 b, std::size_t nb, Out out, C comp) {
  const std::size_t n = na + nb;
  if (n == 0) return;
  const std::size_t tasks = task_count(n, 2048);
  launch_tasks(merge_body<It1, It2, Out, C>{a, b, out, comp, na, nb, (n + tasks - 1) / tasks}, tasks);
}
// a's elements, then of each run of equal ones those that b has more of: a merge of a with what is left of b
template <class It1, class It2, class Out, class C> std::size_t union_indices(It1 a, std::size_t na, It2 b, std::size_t nb, Out out, C comp) {
  using T = typename std::iterator_traits<It2>::value_type;
  T *t = temporary<T>(nb);
  const std::size_t kept = compact_indices<It2, T *, T *, set_keep<It2, It1, C, false>, false>(b, t, t, nb, {b, a, comp, na});
  merge_indices(a, na, t, kept, out, comp);
  release(t);
  return na + kept;
}
// what is left of each range without the other's
template <class It1, class It2, class Out, class C> std::size_t symmetric_indices(It1 a, std::size_t na, It2 b, std::size_t nb, Out out, C comp) {
  using T1 = typename std::iterator_traits<It1>::value_type;
  using T2 = typename std::iterator_traits<It2>::value_type;
  T1 *ta = temporary<T1>(na);
  T2 *tb = temporary<T2>(nb);
  const std::size_t ka = compact_indices<It1, T1 *, T1 *, set_keep<It1, It2, C, false>, false>(a, ta, ta, na, {a, b, comp, nb});
  const std::size_t kb = compact_indices<It2, T2 *, T2 *, set_keep<It2, It1, C, false>, false>(b, tb, tb, nb, {b, a, comp, na});
  merge_indices(ta, ka, tb, kb, out, comp);
  release(ta);
  release(tb);
  return ka + kb;
}
// the two runs of a range into one, through a second array
template <class It, class C> void merge_in_place(It first, std::size_t na, std::size_t nb, C comp) {
  using T = typename std::iterator_traits<It>::value_type;
  T *t = temporary<T>(na + nb);
  merge_indices(first, na, first + na, nb, t, comp);
  launch(copy_back_body<T, It>{t, first}, na + nb);
  release(t);
}

// A stable sort: each piece is sorted by merging (runs of 16 by insertion first), then the pieces are merged pair by pair, each
// merge cut into as many tasks as there are pieces: a task finds by bisection where its part of the output begins in both runs.
template <class A, class B, class C>
inline void merge_into(A &a, std::size_t i, std::size_t ie, std::size_t j, std::size_t je, B &out, std::size_t o, C &comp) {
  while (i < ie && j < je) {
    if (comp(a[j], a[i])) out[o++] = a[j++];
    else out[o++] = a[i++];
  }
  while (i < ie) out[o++] = a[i++];
  while (j < je) out[o++] = a[j++];
}
// how many of the first k merged elements of the runs [s, m) and [m, e) of a are of the first run
template <class A, class C> inline std::size_t merge_cut(A &a, std::size_t s, std::size_t m, std::size_t e, std::size_t k, C &comp) {
  const std::size_t na = m - s, nb = e - m;
  std::size_t lo = k > nb ? k - nb : 0, hi = k < na ? k : na;
  while (lo < hi) {
    const std::size_t i = lo + (hi - lo) / 2, j = k - i;   // (j > 0: i < hi <= k)
    if (!comp(a[m + j - 1], a[s + i])) lo = i + 1;
    else hi = i;
  }
  return lo;
}
template <class A, class B, class C> inline void sort_piece(A &a, B &t, std::size_t begin, std::size_t end, C &comp) {
  for (std::size_t r = begin; r < end; r += 16) {
    const std::size_t re = r + 16 < end ? r + 16 : end;
    for (std::size_t i = r + 1; i < re; i++) {
      auto v = a[i];
      std::size_t j = i;
      for (; j > r && comp(v, a[j - 1]); j--) a[j] = a[j - 1];
      a[j] = v;
    }
  }
  bool in_a = true;
  for (std::size_t w = 16; w < end - begin; w *= 2, in_a = !in_a)
    for (std::size_t r = begin; r < end; r += 2 * w) {
      const std::size_t m = r + w < end ? r + w : end, e = r + 2 * w < end ? r + 2 * w : end;
      if (in_a) merge_into(a, r, m, m, e, t, r, comp);
      else merge_into(t, r, m, m, e, a, r, comp);
    }
  if (!in_a) for (std::size_t i = begin; i < end; i++) a[i] = t[i];
}
template <class It, class T, class C> struct sort_body {
  mutable It a; T *t; mutable C comp;
  std::size_t n, len, width;   // width: the pieces of a run that is merged with the next one (0: sort the pieces)
  bool to_tmp;
  void operator()(std::size_t k) const {
    const std::size_t begin = k * len, end = begin + len < n ? begin + len : n;
    if (begin >= n) return;
    T *tmp = t;
    if (width == 0) return sort_piece(a, tmp, begin, end, comp);
    const std::size_t s = k / (2 * width) * (2 * width) * len;
    const std::size_t m = s + width * len < n ? s + width * len : n, e = s + 2 * width * len < n ? s + 2 * width * len : n;
    const std::size_t k0 = begin - s, k1 = end - s;
    if (to_tmp) {
      const std::size_t i0 = merge_cut(a, s, m, e, k0, comp), i1 = merge_cut(a, s, m, e, k1, comp);
      merge_into(a, s + i0, s + i1, m + (k0 - i0), m + (k1 - i1), tmp, begin, comp);
    } else {
      const std::size_t i0 = merge_cut(tmp, s, m, e, k0, comp), i1 = merge_cut(tmp, s, m, e, k1, comp);
      merge_into(tmp, s + i0, s + i1, m + (k0 - i0), m + (k1 - i1), a, begin, comp);
    }
  }
};
template <class It, class C> void sort_indices(It first, std::size_t n, C comp) {
  using T = typename std::iterator_traits<It>::value_type;
  const std::size_t tasks = task_count(n, 2048), len = (n + tasks - 1) / tasks;
  T *t = static_cast<T *>(::operator new(n * sizeof(T), std::align_val_t(alignof(T) > 64 ? alignof(T) : 64)));
  sort_body<It, T, C> body{first, t, comp, n, len, 0, true};
  launch_tasks(body, tasks);
  for (std::size_t w = 1; w < tasks; w *= 2) {
    body.width = w;
    launch_tasks(body, tasks);
    body.to_tmp = !body.to_tmp;
  }
  if (!body.to_tmp) launch(copy_back_body<T, It>{t, first}, n);
  ::operator delete(t, std::align_val_t(alignof(T) > 64 ? alignof(T) : 64));
}

}  // namespace nfcxx_stdpar

// The overloads for exactly std::execution::par_unseq: more specialized than the library's, which take any policy. A policy
// passed by value is a non-const lvalue in the callee, so const & alone is not enough.
#define NFCXX_PAR_UNSEQ const execution::parallel_unsequenced_policy &
#include "nfcxx_stdpar_algorithms.inc"
#undef NFCXX_PAR_UNSEQ
#define NFCXX_PAR_UNSEQ execution::parallel_unsequenced_policy &
#include "nfcxx_stdpar_algorithms.inc"
#undef NFCXX_PAR_UNSEQ
#define NFCXX_PAR_UNSEQ execution::parallel_unsequenced_policy &&
#include "nfcxx_stdpar_algorithms.inc"
#undef NFCXX_PAR_UNSEQ
#endif
