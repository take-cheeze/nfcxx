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
#include <execution>
#include <functional>
#include <iterator>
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
  const std::size_t step = (std::size_t)__nfcxx_nctaid_x() * __nfcxx_ntid_x();
  for (std::size_t i = (std::size_t)__nfcxx_ctaid_x() * __nfcxx_ntid_x() + __nfcxx_tid_x(); i < n; i += step) f(i);
}

template <class F> inline bool launch_gpu(F, std::size_t) {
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
};
inline image *images = nullptr;
struct image_registrar {
  explicit image_registrar(image *i) { i->next = images, images = i; }
};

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

// The kernel of closure type `type` (typeid(F).name()), in whichever image has it.
inline void *find_kernel(const char *type) {
  static std::mutex lock;
  static std::unordered_map<std::string, void *> found;
  std::lock_guard<std::mutex> guard(lock);
  const auto hit = found.find(type);
  if (hit != found.end()) return hit->second;
  driver &d = the_driver();
  const std::string t = demangle(type);
  const std::string want = "void nfcxx_stdpar::__nfcxx_range_kernel<" + t + (t.back() == '>' ? " " : "") + ">(" + t + ", unsigned long)";
  for (image *im = images; im; im = im->next)
    for (int i = 0; i < im->count; i++) {
      if (demangle(im->names[i]) != want) continue;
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
      const int e = d.function(&fn, im->module, im->names[i]);
      if (e) die("the device image has no such entry", e);
      return found[type] = fn;
    }
  return found[type] = nullptr;  // not lowered (the build said why), or an object built without the device pass
}
}  // namespace rt

template <class F> inline bool launch_gpu(F f, std::size_t n) {
  if constexpr (std::is_trivially_copyable_v<F>) {
    rt::driver &d = rt::the_driver();
    void *kernel = d.ok ? rt::find_kernel(typeid(F).name()) : nullptr;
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

#endif  // host

template <class It>
inline constexpr bool random_access = std::is_base_of_v<std::random_access_iterator_tag, typename std::iterator_traits<It>::iterator_category>;

// The loop bodies: named, so that the two passes give each instance one name. Their members are mutable: the standard lets an
// algorithm's function objects and iterators have non-const operators.
template <class It, class F> struct each_body {
  mutable It first; mutable F f;
  void operator()(std::size_t i) const { f(first[i]); }
};
template <class It, class Out, class Op> struct map_body {
  mutable It first; mutable Out out; mutable Op op;
  void operator()(std::size_t i) const { out[i] = op(first[i]); }
};
template <class It1, class It2, class Out, class Op> struct zip_body {
  mutable It1 a; mutable It2 b; mutable Out out; mutable Op op;
  void operator()(std::size_t i) const { out[i] = op(a[i], b[i]); }
};
template <class It, class T> struct fill_body {
  mutable It first; T value;
  void operator()(std::size_t i) const { first[i] = value; }
};
template <class It, class Out> struct copy_body {
  mutable It first; mutable Out out;
  void operator()(std::size_t i) const { out[i] = first[i]; }
};
// Thread t of `lanes` (whole blocks of 256, so every thread of a block is here) reduces the elements t, t + lanes, ...; the
// block then combines its threads' results in shared memory, and its first thread writes the one result the host reads.
template <class T, class Get, class Op> struct reduce_body {
  mutable Get get; mutable Op op; T *part; std::size_t lanes, n;
  void operator()(std::size_t t) const {
#ifdef __NFCXX_STDPAR_DEVICE__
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
  auto operator()(std::size_t i) const { return u(first[i]); }
};
template <class It1, class It2, class B> struct get_two {
  mutable It1 a; mutable It2 b; mutable B bin;
  auto operator()(std::size_t i) const { return bin(a[i], b[i]); }
};
struct same {
  template <class X> X operator()(const X &x) const { return x; }
};

template <class T, class Get, class Op> T reduce_indices(std::size_t n, T init, Get get, Op op) {
  static_assert(std::is_trivially_copyable_v<T>, "nfcxx stdpar: a reduction's type must be trivially copyable");
  if (n == 0) return init;
  static_assert(sizeof(T) <= 128, "nfcxx stdpar: a reduction's type is at most 128 bytes");
  const std::size_t lanes = ((n < 16384 ? n : 16384) + 255) / 256 * 256;
  T *part = static_cast<T *>(scratch(lanes / 256 * sizeof(T)));
  if (launch_gpu(reduce_body<T, Get, Op>{get, op, part, lanes, n}, lanes)) {
#ifndef __NFCXX_STDPAR_DEVICE__
    const std::size_t blocks = ((n < lanes ? n : lanes) + 255) / 256;
    for (std::size_t k = 0; k < blocks; k++) init = op(init, part[k]);
#endif
    return init;
  }
#ifndef __NFCXX_STDPAR_DEVICE__
  if (rt::trace()) std::fprintf(stderr, "nfcxx stdpar: host, %zu indices\n", n);
  for (std::size_t i = 0; i < n; i++) init = op(init, get(i));
#endif
  return init;
}

}  // namespace nfcxx_stdpar

// The overloads for exactly std::execution::par_unseq: more specialized than the library's, which take any policy.
namespace std {

template <class It, class F>
void for_each(const execution::parallel_unsequenced_policy &, It first, It last, F f) {
  if constexpr (nfcxx_stdpar::random_access<It>)
    nfcxx_stdpar::launch(nfcxx_stdpar::each_body<It, F>{first, f}, static_cast<size_t>(last - first));
  else
    std::for_each(first, last, f);
}

template <class It, class Size, class F>
It for_each_n(const execution::parallel_unsequenced_policy &, It first, Size n, F f) {
  if constexpr (nfcxx_stdpar::random_access<It>) {
    if (n <= 0) return first;
    nfcxx_stdpar::launch(nfcxx_stdpar::each_body<It, F>{first, f}, static_cast<size_t>(n));
    return first + n;
  } else {
    return std::for_each_n(first, n, f);
  }
}

template <class It, class Out, class Op>
Out transform(const execution::parallel_unsequenced_policy &, It first, It last, Out out, Op op) {
  if constexpr (nfcxx_stdpar::random_access<It> && nfcxx_stdpar::random_access<Out>) {
    const size_t n = static_cast<size_t>(last - first);
    nfcxx_stdpar::launch(nfcxx_stdpar::map_body<It, Out, Op>{first, out, op}, n);
    return out + n;
  } else {
    return std::transform(first, last, out, op);
  }
}

template <class It1, class It2, class Out, class Op>
Out transform(const execution::parallel_unsequenced_policy &, It1 first, It1 last, It2 second, Out out, Op op) {
  if constexpr (nfcxx_stdpar::random_access<It1> && nfcxx_stdpar::random_access<It2> && nfcxx_stdpar::random_access<Out>) {
    const size_t n = static_cast<size_t>(last - first);
    nfcxx_stdpar::launch(nfcxx_stdpar::zip_body<It1, It2, Out, Op>{first, second, out, op}, n);
    return out + n;
  } else {
    return std::transform(first, last, second, out, op);
  }
}

template <class It, class T>
void fill(const execution::parallel_unsequenced_policy &, It first, It last, const T &value) {
  if constexpr (nfcxx_stdpar::random_access<It>)
    nfcxx_stdpar::launch(nfcxx_stdpar::fill_body<It, T>{first, value}, static_cast<size_t>(last - first));
  else
    std::fill(first, last, value);
}

template <class It, class Size, class T>
It fill_n(const execution::parallel_unsequenced_policy &, It first, Size n, const T &value) {
  if constexpr (nfcxx_stdpar::random_access<It>) {
    if (n <= 0) return first;
    nfcxx_stdpar::launch(nfcxx_stdpar::fill_body<It, T>{first, value}, static_cast<size_t>(n));
    return first + n;
  } else {
    return std::fill_n(first, n, value);
  }
}

template <class It, class Out>
Out copy(const execution::parallel_unsequenced_policy &, It first, It last, Out out) {
  if constexpr (nfcxx_stdpar::random_access<It> && nfcxx_stdpar::random_access<Out>) {
    const size_t n = static_cast<size_t>(last - first);
    nfcxx_stdpar::launch(nfcxx_stdpar::copy_body<It, Out>{first, out}, n);
    return out + n;
  } else {
    return std::copy(first, last, out);
  }
}

template <class It, class T, class R, class U>
T transform_reduce(const execution::parallel_unsequenced_policy &, It first, It last, T init, R reduce_op, U unary) {
  if constexpr (nfcxx_stdpar::random_access<It>)
    return nfcxx_stdpar::reduce_indices(static_cast<size_t>(last - first), init, nfcxx_stdpar::get_one<It, U>{first, unary}, reduce_op);
  else
    return std::transform_reduce(first, last, init, reduce_op, unary);
}

template <class It1, class It2, class T, class R, class B>
T transform_reduce(const execution::parallel_unsequenced_policy &, It1 first, It1 last, It2 second, T init, R reduce_op, B binary) {
  if constexpr (nfcxx_stdpar::random_access<It1> && nfcxx_stdpar::random_access<It2>)
    return nfcxx_stdpar::reduce_indices(static_cast<size_t>(last - first), init,
                                        nfcxx_stdpar::get_two<It1, It2, B>{first, second, binary}, reduce_op);
  else
    return std::transform_reduce(first, last, second, init, reduce_op, binary);
}

template <class It1, class It2, class T>
T transform_reduce(const execution::parallel_unsequenced_policy &p, It1 first, It1 last, It2 second, T init) {
  return std::transform_reduce(p, first, last, second, init, plus<>(), multiplies<>());
}

template <class It, class T, class Op>
T reduce(const execution::parallel_unsequenced_policy &p, It first, It last, T init, Op op) {
  return std::transform_reduce(p, first, last, init, op, nfcxx_stdpar::same{});
}
template <class It, class T>
T reduce(const execution::parallel_unsequenced_policy &p, It first, It last, T init) {
  return std::reduce(p, first, last, init, plus<>());
}
template <class It>
typename iterator_traits<It>::value_type reduce(const execution::parallel_unsequenced_policy &p, It first, It last) {
  return std::reduce(p, first, last, typename iterator_traits<It>::value_type{}, plus<>());
}

}  // namespace std
#endif
