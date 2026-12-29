// C++ AMP on nfcxx's SYCL subset (docs/notes/amp.md), built by scripts/sycl-build.rb --amp. A kernel is a SYCL kernel, so it runs as C++ loops (--cpu) or on a GPU (--backend=vulkan).
//
// restrict(...) is nfcxx's front end's (docs/notes/amp.md): overloads and checks. Another compiler erases it with a macro.
// Not supported: textures, short vectors, Direct3D interop. A kernel cannot capture a concurrency::array by reference on
// a GPU: capture an array_view of it.
//
// Data model: a data source (the host memory under array_views, or the memory an array owns) has a USM shadow that kernels
// use. The host memory is the truth for host code. A launch uploads the sources its closure points into and marks them
// written; synchronize(), a host access through a view, and the death of the last view copy them back (as vcamp does).
#ifndef NFCXX_AMP_H
#define NFCXX_AMP_H

// POSIX declares ::index() in <strings.h>, which makes `index<2>` ambiguous after `using namespace concurrency`.
// Renaming it here works when amp.h is included before any other header that pulls <strings.h> in.
#define index nfcxx_libc_index
#include <strings.h>
#undef index

#ifndef NFCXX_SYCL_CACHED_HEAP
#define NFCXX_SYCL_CACHED_HEAP  // the host reads kernels' results out of the heap (rt_vulkan.hpp)
#endif
#ifndef NFCXX_SYCL_DEVICE_DATA
#define NFCXX_SYCL_DEVICE_DATA  // views' and arrays' data in device memory (rt_vulkan.hpp)
#endif
#include <sycl/sycl.hpp>

#include <algorithm>
#include <chrono>
#include <climits>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <future>
#include <iterator>
#include <mutex>
#include <stdexcept>
#include <string>
#include <type_traits>
#include <vector>

// nfcxx's front end knows restrict(...) (-fcppamp, which --amp passes); other compilers drop it
#ifndef __NFCXX_CPPAMP__
#define restrict(...)
#endif
#ifdef __GNUC__
#pragma GCC system_header  // calls from here are not held to the caller's restriction
#endif
// one object per tile: the tiles run one after another on the CPU, and the SPIR-V emitter puts a kernel's thread_local
// variables in the work-group's memory
#define tile_static static thread_local

namespace Concurrency {

// MSVC's get_error_code() is an HRESULT; here it is E_FAIL for all of them
class runtime_exception : public std::runtime_error {
 public:
  explicit runtime_exception(const char *what, int code = (int)0x80004005) : std::runtime_error(what), code_(code) {}
  int get_error_code() const { return code_; }

 private:
  int code_;
};
class invalid_compute_domain : public runtime_exception {
 public:
  using runtime_exception::runtime_exception;
};
class out_of_memory : public runtime_exception {
 public:
  using runtime_exception::runtime_exception;
};
class unsupported_feature : public runtime_exception {
 public:
  using runtime_exception::runtime_exception;
};
// never thrown: nothing here takes a device away
class accelerator_view_removed : public runtime_exception {
 public:
  using runtime_exception::runtime_exception;
  int get_view_removed_reason() const { return get_error_code(); }
};

enum access_type { access_type_none, access_type_read, access_type_write, access_type_read_write, access_type_auto };
enum queuing_mode { queuing_mode_immediate, queuing_mode_automatic };

// ------------------------------------------------------------------------------------------------ index, extent

namespace details {
// the operators index and extent share; D is the derived class
template <class D, int N> struct vec_base {
  int v[N];
  // a loop, not `= {}`: that reaches the device IR as a zero-filled static object, which the Vulkan emitter refuses
  vec_base() { for (int d = 0; d < N; d++) v[d] = 0; }
  int operator[](int i) const { return v[i]; }
  int &operator[](int i) { return v[i]; }
  D &self() { return *static_cast<D *>(this); }
  const D &self() const { return *static_cast<const D *>(this); }
#define NFCXX_AMP_OP(op)                                                                                  \
  D &operator op##=(const D &o) { for (int d = 0; d < N; d++) v[d] op## = o.v[d]; return self(); }        \
  D &operator op##=(int s) { for (int d = 0; d < N; d++) v[d] op## = s; return self(); }                  \
  friend D operator op(const D &a, const D &b) { D r = a; r op## = b; return r; }                         \
  friend D operator op(const D &a, int s) { D r = a; r op## = s; return r; }                              \
  friend D operator op(int s, const D &a) { D r; for (int d = 0; d < N; d++) r.v[d] = s; r op## = a; return r; }
  NFCXX_AMP_OP(+)
  NFCXX_AMP_OP(-)
  NFCXX_AMP_OP(*)
  NFCXX_AMP_OP(/)
  NFCXX_AMP_OP(%)
#undef NFCXX_AMP_OP
  D &operator++() { return self() += 1; }
  D &operator--() { return self() -= 1; }
  D operator++(int) { D r = self(); self() += 1; return r; }
  D operator--(int) { D r = self(); self() -= 1; return r; }
  friend bool operator==(const D &a, const D &b) {
    for (int d = 0; d < N; d++) if (a.v[d] != b.v[d]) return false;
    return true;
  }
  friend bool operator!=(const D &a, const D &b) { return !(a == b); }
};
}  // namespace details

template <int N> class index : public details::vec_base<index<N>, N> {
 public:
  static const int rank = N;
  typedef int value_type;
  index() = default;
  template <int M = N, std::enable_if_t<M == 1, int> = 0> index(int i0) { this->v[0] = i0; }
  template <int M = N, std::enable_if_t<M == 2, int> = 0> index(int i0, int i1) { this->v[0] = i0; this->v[1] = i1; }
  template <int M = N, std::enable_if_t<M == 3, int> = 0> index(int i0, int i1, int i2) {
    this->v[0] = i0; this->v[1] = i1; this->v[2] = i2;
  }
  explicit index(const int *p) { for (int d = 0; d < N; d++) this->v[d] = p[d]; }
};

template <int D0, int D1 = 0, int D2 = 0> class tiled_extent;

template <int N> class extent : public details::vec_base<extent<N>, N> {
 public:
  static const int rank = N;
  typedef int value_type;
  extent() = default;
  template <int M = N, std::enable_if_t<M == 1, int> = 0> explicit extent(int e0) { this->v[0] = e0; }
  template <int M = N, std::enable_if_t<M == 2, int> = 0> extent(int e0, int e1) { this->v[0] = e0; this->v[1] = e1; }
  template <int M = N, std::enable_if_t<M == 3, int> = 0> extent(int e0, int e1, int e2) {
    this->v[0] = e0; this->v[1] = e1; this->v[2] = e2;
  }
  explicit extent(const int *p) { for (int d = 0; d < N; d++) this->v[d] = p[d]; }
  unsigned size() const { unsigned s = 1; for (int d = 0; d < N; d++) s *= (unsigned)this->v[d]; return s; }
  bool contains(const index<N> &i) const {
    for (int d = 0; d < N; d++) if (i.v[d] < 0 || i.v[d] >= this->v[d]) return false;
    return true;
  }
  extent operator+(const index<N> &i) const { extent r = *this; for (int d = 0; d < N; d++) r.v[d] += i.v[d]; return r; }
  extent operator-(const index<N> &i) const { extent r = *this; for (int d = 0; d < N; d++) r.v[d] -= i.v[d]; return r; }
  template <int D0> tiled_extent<D0> tile() const { static_assert(N == 1, "one tile size needs rank 1"); return tiled_extent<D0>(*this); }
  template <int D0, int D1> tiled_extent<D0, D1> tile() const {
    static_assert(N == 2, "two tile sizes need rank 2");
    return tiled_extent<D0, D1>(*this);
  }
  template <int D0, int D1, int D2> tiled_extent<D0, D1, D2> tile() const {
    static_assert(N == 3, "three tile sizes need rank 3");
    return tiled_extent<D0, D1, D2>(*this);
  }
};

// ------------------------------------------------------------------------------------------------ tiles

template <int D0, int D1, int D2> class tiled_extent : public extent<D2 ? 3 : D1 ? 2 : 1> {
  static_assert(D0 > 0 && D1 >= 0 && D2 >= 0 && (D1 || !D2), "tile sizes are positive");

 public:
  static const int rank = D2 ? 3 : D1 ? 2 : 1;
  static const int tile_dim0 = D0;
  static const int tile_dim1 = D1;
  static const int tile_dim2 = D2;
  tiled_extent() = default;
  tiled_extent(const extent<rank> &e) : extent<rank>(e) {}
  extent<rank> get_tile_extent() const {
    const int t[3] = {D0, D1, D2};
    return extent<rank>(t);
  }
  // the next larger / smaller extent that the tiles divide
  tiled_extent pad() const {
    const int t[3] = {D0, D1, D2};
    tiled_extent r = *this;
    for (int d = 0; d < rank; d++) r[d] = (r[d] + t[d] - 1) / t[d] * t[d];
    return r;
  }
  tiled_extent truncate() const {
    const int t[3] = {D0, D1, D2};
    tiled_extent r = *this;
    for (int d = 0; d < rank; d++) r[d] = r[d] / t[d] * t[d];
    return r;
  }
};

// Every barrier is a full one, which is at least as strong as each of the fences AMP names.
class tile_barrier {
 public:
  void wait() const {
#ifdef __NFCXX_SYCL_DEVICE__
    __nfcxx_sycl_barrier();
#else
    sycl::detail::barrier_on_host();
#endif
  }
  void wait_with_all_memory_fence() const { wait(); }
  void wait_with_global_memory_fence() const { wait(); }
  void wait_with_tile_static_memory_fence() const { wait(); }
};

// the free functions name the barrier they go through
inline void all_memory_fence(const tile_barrier &b) { b.wait(); }
inline void global_memory_fence(const tile_barrier &b) { b.wait(); }
inline void tile_static_memory_fence(const tile_barrier &b) { b.wait(); }

template <int D0, int D1 = 0, int D2 = 0> class tiled_index {
 public:
  static const int rank = D2 ? 3 : D1 ? 2 : 1;
  static const int tile_dim0 = D0;
  static const int tile_dim1 = D1;
  static const int tile_dim2 = D2;
  const index<rank> global;
  const index<rank> local;
  const index<rank> tile;
  const index<rank> tile_origin;
  const tile_barrier barrier;
  tiled_index(const index<rank> &g, const index<rank> &l, const index<rank> &t)
      : global(g), local(l), tile(t), tile_origin(g - l), barrier() {}
  operator index<rank>() const { return global; }
  extent<rank> get_tile_extent() const {
    const int t[3] = {D0, D1, D2};
    return extent<rank>(t);
  }
};

// ------------------------------------------------------------------------------------------------ accelerators

#ifndef __NFCXX_SYCL_DEVICE__
namespace details {
inline sycl::device accelerator_device();
}
#endif

// There is one accelerator: the SYCL queue's device (--backend), or the host itself with --cpu. Every accelerator and
// accelerator_view names it, and everything queued on it has finished when a call returns.
class accelerator;
class completion_future;
class accelerator_view {
 public:
  queuing_mode get_queuing_mode() const { return mode_; }
  accelerator get_accelerator() const;
  bool get_is_debug() const { return false; }
  unsigned get_version() const { return 0x000b0000; }
  void flush() const {}
  void wait() const {}
  completion_future create_marker() const;
  friend bool operator==(const accelerator_view &, const accelerator_view &) { return true; }
  friend bool operator!=(const accelerator_view &, const accelerator_view &) { return false; }

 private:
  friend class accelerator;
  queuing_mode mode_ = queuing_mode_automatic;
};
class accelerator {
 public:
  static constexpr const wchar_t *default_accelerator = L"default";
  static constexpr const wchar_t *cpu_accelerator = L"cpu";
  static constexpr const wchar_t *direct3d_warp = L"direct3d\\warp";
  static constexpr const wchar_t *direct3d_ref = L"direct3d\\ref";
  // asks the device (starting its runtime) for what it can say
  accelerator() {
#ifndef __NFCXX_SYCL_DEVICE__
    const sycl::device d = details::accelerator_device();
    const std::string name = d.get_info<sycl::info::device::name>();
    description.assign(name.begin(), name.end());
    dedicated_memory = d.is_gpu() ? (size_t)(d.get_info<sycl::info::device::global_mem_size>() / 1024) : 0;
    is_emulated = !d.is_gpu();
    supports_double_precision = supports_limited_double_precision = d.has(sycl::aspect::fp64);
    supports_cpu_shared_memory = !d.is_gpu();
#endif
  }
  explicit accelerator(const wchar_t *path) : accelerator() { device_path = path; }

  // what MSVC has as read-only properties; do not assign to them
  std::wstring device_path = default_accelerator;
  std::wstring description;
  unsigned version = 0x000b0000;
  size_t dedicated_memory = 0;  // in KB; 0 for the host
  bool is_emulated = false;
  bool is_debug = false;
  bool has_display = false;
  bool supports_double_precision = false;  // false where the SYCL layer cannot tell, as on Vulkan
  bool supports_limited_double_precision = false;
  bool supports_cpu_shared_memory = false;
  accelerator_view default_view;
  access_type default_cpu_access_type = access_type_auto;

  std::wstring get_device_path() const { return device_path; }
  std::wstring get_description() const { return description; }
  unsigned get_version() const { return version; }
  size_t get_dedicated_memory() const { return dedicated_memory; }
  bool get_is_emulated() const { return is_emulated; }
  bool get_is_debug() const { return is_debug; }
  bool get_has_display() const { return has_display; }
  bool get_supports_double_precision() const { return supports_double_precision; }
  bool get_supports_limited_double_precision() const { return supports_limited_double_precision; }
  bool get_supports_cpu_shared_memory() const { return supports_cpu_shared_memory; }
  access_type get_default_cpu_access_type() const { return default_cpu_access_type; }
  bool set_default_cpu_access_type(access_type t) { default_cpu_access_type = t; return true; }
  accelerator_view get_default_view() const { return default_view; }
  accelerator_view create_view(queuing_mode mode = queuing_mode_automatic) const {
    accelerator_view v;
    v.mode_ = mode;
    return v;
  }
  static std::vector<accelerator> get_all() { return std::vector<accelerator>(1); }
  static bool set_default(const std::wstring &) { return true; }
  static accelerator_view get_auto_selection_view() { return accelerator_view(); }
  friend bool operator==(const accelerator &, const accelerator &) { return true; }
  friend bool operator!=(const accelerator &, const accelerator &) { return false; }
};
inline accelerator accelerator_view::get_accelerator() const { return accelerator(); }

// nothing is left to wait for: what made it had finished
class completion_future {
 public:
  void get() const {}
  void wait() const {}
  template <class Rep, class Period> std::future_status wait_for(const std::chrono::duration<Rep, Period> &) const {
    return std::future_status::ready;
  }
  template <class Clock, class Duration> std::future_status wait_until(const std::chrono::time_point<Clock, Duration> &) const {
    return std::future_status::ready;
  }
  bool valid() const { return true; }
  template <class F> void then(const F &f) const { f(); }
};
inline completion_future accelerator_view::create_marker() const { return completion_future(); }

// ------------------------------------------------------------------------------------------------ data sources

#ifndef __NFCXX_SYCL_DEVICE__
namespace details {

struct source {
  char *host = nullptr;      // the program's memory, or `owned_mem`
  char *dev = nullptr;       // the shadow kernels address: device memory, which the host does not follow (or USM)
  size_t bytes = 0;
  bool owned = false;        // no program memory under it: nothing to write back when it dies
  bool host_valid = true;    // the host copy has the latest data
  bool dev_valid = false;    // the shadow has the latest data
  int refs = 0;
  std::vector<char> owned_mem;
};

struct runtime {
  std::recursive_mutex mutex;
  sycl::queue queue;
  std::vector<source *> sources;
  std::vector<std::pair<const char *, size_t>> arrays;  // live array and texture objects, which kernels may refer to
};
// never destroyed: views with static storage may die after any other static object
inline runtime &rt() { static runtime *r = new runtime; return *r; }
inline bool &in_kernel() { static thread_local bool b = false; return b; }
inline sycl::device accelerator_device() { return rt().queue.get_device(); }

// The memory of the shadows. A backend without device memory of its own takes USM, which the host copies directly.
inline char *device_new(size_t bytes) {
#ifdef NFCXX_SYCL_VULKAN
  return static_cast<char *>(sycl::detail::backend_device_alloc(bytes));
#else
  return static_cast<char *>(sycl::malloc_shared(bytes ? bytes : 1, rt().queue));
#endif
}
inline void device_delete(char *p) {
#ifdef NFCXX_SYCL_VULKAN
  sycl::detail::backend_device_free(p);
#else
  sycl::free(p, rt().queue);
#endif
}
inline void to_device(char *dev, const void *host, size_t bytes) {
#ifdef NFCXX_SYCL_VULKAN
  sycl::detail::backend_device_write(dev, host, bytes);
#else
  std::memcpy(dev, host, bytes);
#endif
}
// a mirror, which only the launch that follows reads
inline void to_device_at_launch(char *dev, const void *host, size_t bytes) {
#ifdef NFCXX_SYCL_VULKAN
  sycl::detail::backend_device_write_at_launch(dev, host, bytes);
#else
  std::memcpy(dev, host, bytes);
#endif
}
inline void from_device(void *host, const char *dev, size_t bytes) {
#ifdef NFCXX_SYCL_VULKAN
  sycl::detail::backend_device_read(host, dev, bytes);
#else
  std::memcpy(host, dev, bytes);
#endif
}

inline void download(source *s) {
  if (!s->host_valid) {
    from_device(s->host, s->dev, s->bytes);
    s->host_valid = true;
  }
}

inline source *new_source(void *host, size_t bytes) {
  runtime &r = rt();
  source *s = new source;
  s->bytes = bytes;
  if (host) {
    s->host = static_cast<char *>(host);
  } else {
    s->owned = true;
    s->owned_mem.resize(bytes);
    s->host = s->owned_mem.data();
  }
  s->dev = device_new(bytes);
  if (!s->dev) throw out_of_memory("amp: out of accelerator memory");
  r.sources.push_back(s);
  return s;
}

// the source that holds [host, host + bytes), made if there is none; `base` gets the byte offset of host in it
inline source *attach(void *host, size_t bytes, size_t &base) {
  runtime &r = rt();
  std::lock_guard<std::recursive_mutex> lock(r.mutex);
  char *p = static_cast<char *>(host);
  base = 0;
  for (source *s : r.sources) {
    if (s->owned || p + bytes <= s->host || p >= s->host + s->bytes) continue;
    if (p >= s->host && p + bytes <= s->host + s->bytes) {
      base = (size_t)(p - s->host);
      s->refs++;
      return s;
    }
    throw runtime_exception("amp: an array_view partly overlaps the data of another one (make the larger view first)");
  }
  source *s = new_source(host, bytes);
  s->refs++;
  return s;
}

inline void retain(source *s) {
  if (!s) return;
  std::lock_guard<std::recursive_mutex> lock(rt().mutex);
  s->refs++;
}

inline void release(source *s) {
  if (!s) return;
  runtime &r = rt();
  std::lock_guard<std::recursive_mutex> lock(r.mutex);
  if (--s->refs) return;
  if (!s->owned) download(s);
  r.sources.erase(std::find(r.sources.begin(), r.sources.end(), s));
  device_delete(s->dev);
  delete s;
}

// Host code is about to use the host copy.
inline void host_access(source *s, bool write) {
  if (!s || (s->host_valid && (!write || !s->dev_valid))) return;  // every element access comes through here
  std::lock_guard<std::recursive_mutex> lock(rt().mutex);
  download(s);
  if (write) s->dev_valid = false;
}

// A launch. A kernel that captured an array or a texture by reference holds the address of the object, in the program's
// memory: for the length of the launch the closure points to a copy of the object that the accelerator can address. The
// sources that the closure, or such an object, points into are uploaded and marked as written by the kernel.
class launch {
 public:
  launch(void *closure, size_t size) {
    runtime &r = rt();
    char *bytes = static_cast<char *>(closure);
    std::vector<std::pair<const char *, char *>> copies;  // object, its copy
    for (size_t off = 0; off + sizeof(char *) <= size; off += sizeof(char *)) {
      char *p;
      std::memcpy(&p, bytes + off, sizeof(p));
      for (const auto &a : r.arrays) {
        if (p < a.first || p >= a.first + a.second) continue;
        char *copy = nullptr;
        for (const auto &c : copies)
          if (c.first == a.first) copy = c.second;
        if (!copy) {
          copy = device_new(a.second);
          if (!copy) throw out_of_memory("amp: out of accelerator memory");
          mirrors_.push_back(copy);
          pending_.push_back({copy, a});
          copies.push_back({a.first, copy});
          scan(a.first, a.second);
        }
        char *q = copy + (p - a.first);
        std::memcpy(bytes + off, &q, sizeof(q));
        break;
      }
    }
    for (const auto &m : pending_) to_device_at_launch(m.first, m.second.first, m.second.second);
    scan(bytes, size);
    for (source *s : used_) {
      if (!s->dev_valid) {
        to_device(s->dev, s->host, s->bytes);
        s->dev_valid = true;
      }
      s->host_valid = false;
    }
  }
  launch(const launch &) = delete;
  ~launch() {
    for (char *m : mirrors_) device_delete(m);
  }

 private:
  std::vector<source *> used_;
  std::vector<char *> mirrors_;
  std::vector<std::pair<char *, std::pair<const char *, size_t>>> pending_;  // a mirror, and the object it copies
  void scan(const char *bytes, size_t size) {
    for (size_t off = 0; off + sizeof(char *) <= size; off += sizeof(char *)) {
      char *p;
      std::memcpy(&p, bytes + off, sizeof(p));
      for (source *s : rt().sources)
        if (p == s->dev && std::find(used_.begin(), used_.end(), s) == used_.end()) used_.push_back(s);
    }
  }
};

}  // namespace details
#endif

// ------------------------------------------------------------------------------------------------ array_view

template <class T, int N = 1> class array_view;
template <class T, int N = 1> class array;

namespace details {
struct source;
struct tag {};
// data() and size(): a std::vector or std::array, not an array_view (which has no size())
template <class C, class T> struct is_container {
  template <class U>
  static auto test(int) -> decltype(std::declval<U &>().size(), std::is_convertible<decltype(std::declval<U &>().data()), T *>());
  template <class> static std::false_type test(...);
  static constexpr bool value = decltype(test<C>(0))::value;
};
}  // namespace details

template <class T, int N> class array_view {
  typedef std::remove_const_t<T> U;
  typedef ::Concurrency::extent<N> extent_t;
  typedef ::Concurrency::index<N> index_t;
  template <class, int> friend class array_view;
  template <class, int> friend class array;

 public:
  static const int rank = N;
  typedef T value_type;

  extent_t extent;

  array_view(const extent_t &e, T *src) : extent(e) { init(const_cast<U *>(src)); }
  template <class C, std::enable_if_t<details::is_container<C, T>::value, int> = 0>
  array_view(const extent_t &e, C &src) : extent(e) {
    if (src.size() < (size_t)e.size()) fail("amp: the container has fewer elements than the extent");
    init(const_cast<U *>(static_cast<const U *>(src.data())));
  }
  // an array_view without a data source
  explicit array_view(const extent_t &e) : extent(e) { init(nullptr); }

  template <int M = N, std::enable_if_t<M == 1, int> = 0> array_view(int e0, T *src) : array_view(extent_t(e0), src) {}
  template <int M = N, std::enable_if_t<M == 2, int> = 0> array_view(int e0, int e1, T *src) : array_view(extent_t(e0, e1), src) {}
  template <int M = N, std::enable_if_t<M == 3, int> = 0>
  array_view(int e0, int e1, int e2, T *src) : array_view(extent_t(e0, e1, e2), src) {}
  template <class C, int M = N, std::enable_if_t<M == 1 && details::is_container<C, T>::value, int> = 0>
  array_view(int e0, C &src) : array_view(extent_t(e0), src) {}
  template <class C, int M = N, std::enable_if_t<M == 2 && details::is_container<C, T>::value, int> = 0>
  array_view(int e0, int e1, C &src) : array_view(extent_t(e0, e1), src) {}
  template <class C, int M = N, std::enable_if_t<M == 3 && details::is_container<C, T>::value, int> = 0>
  array_view(int e0, int e1, int e2, C &src) : array_view(extent_t(e0, e1, e2), src) {}
  template <class C, int M = N, std::enable_if_t<M == 1 && details::is_container<C, T>::value, int> = 0>
  explicit array_view(C &src) : array_view(extent_t((int)src.size()), src) {}
  template <int M = N, std::enable_if_t<M == 1, int> = 0> explicit array_view(int e0) : array_view(extent_t(e0)) {}
  template <int Size, int M = N, std::enable_if_t<M == 1, int> = 0>
  explicit array_view(T (&src)[Size]) : array_view(extent_t(Size), &src[0]) {}

  array_view(array<U, N> &a);
  // MSVC also binds a temporary array here; the view keeps its data alive
  array_view(array<U, N> &&a) : array_view(static_cast<array<U, N> &>(a)) {}
  template <class V = T, std::enable_if_t<std::is_const<V>::value, int> = 0> array_view(const array<U, N> &a);
  template <class V, std::enable_if_t<std::is_same<const V, T>::value && !std::is_same<V, T>::value, int> = 0>
  array_view(const array_view<V, N> &o) : extent(o.extent) { copy_fields(o); retain(); }

#ifdef __NFCXX_SYCL_DEVICE__
  // trivial on the device, where a kernel passes views by value
  array_view(const array_view &) = default;
  array_view &operator=(const array_view &) = default;
  ~array_view() = default;
#else
  array_view(const array_view &o) : extent(o.extent) { copy_fields(o); retain(); }
  array_view &operator=(const array_view &o) {
    if (this != &o) {
      details::source *old = src_;
      extent = o.extent;
      copy_fields(o);
      retain();
      details::release(old);
    }
    return *this;
  }
  ~array_view() { details::release(src_); }
#endif

  extent_t get_extent() const { return extent; }

  T &operator[](const index_t &i) const { return at(linear(i)); }
  T &operator()(const index_t &i) const { return at(linear(i)); }
  template <int M = N, std::enable_if_t<M == 2, int> = 0> T &operator()(int i0, int i1) const { return at(linear(index_t(i0, i1))); }
  template <int M = N, std::enable_if_t<M == 3, int> = 0> T &operator()(int i0, int i1, int i2) const {
    return at(linear(index_t(i0, i1, i2)));
  }
  // v[i]: the element at rank 1, else the view of one row
  decltype(auto) operator[](int i) const {
    if constexpr (N == 1) {
      return at(i * stride_[0]);
    } else {
      array_view<T, N - 1> r{details::tag()};
      r.src_ = src_; r.dev_ = dev_; r.host_ = host_; r.base_ = base_ + i * stride_[0];
      for (int d = 1; d < N; d++) { r.extent[d - 1] = extent[d]; r.stride_[d - 1] = stride_[d]; }
      r.retain();
      return r;
    }
  }
  decltype(auto) operator()(int i) const { return (*this)[i]; }

  array_view section(const index_t &origin, const extent_t &e) const {
#ifndef __NFCXX_SYCL_DEVICE__
    for (int d = 0; d < N; d++)
      if (origin[d] < 0 || e[d] < 0 || origin[d] + e[d] > extent[d]) fail("amp: a section outside the array_view");
#endif
    array_view r(*this);
    r.base_ += linear(origin);
    r.extent = e;
    return r;
  }
  array_view section(const index_t &origin) const {
    extent_t e = extent;
    for (int d = 0; d < N; d++) e[d] -= origin[d];
    return section(origin, e);
  }
  array_view section(const extent_t &e) const { return section(index_t(), e); }
  template <int M = N, std::enable_if_t<M == 1, int> = 0> array_view section(int i0, int e0) const {
    return section(index_t(i0), extent_t(e0));
  }
  template <int M = N, std::enable_if_t<M == 2, int> = 0> array_view section(int i0, int i1, int e0, int e1) const {
    return section(index_t(i0, i1), extent_t(e0, e1));
  }
  template <int M = N, std::enable_if_t<M == 3, int> = 0>
  array_view section(int i0, int i1, int i2, int e0, int e1, int e2) const {
    return section(index_t(i0, i1, i2), extent_t(e0, e1, e2));
  }
  template <int K> array_view<T, K> view_as(const ::Concurrency::extent<K> &e) const {
    static_assert(N == 1, "view_as needs a view of rank 1");
#ifndef __NFCXX_SYCL_DEVICE__
    if (e.size() > extent.size()) fail("amp: view_as needs more elements than the view has");
#endif
    array_view<T, K> r{details::tag()};
    r.src_ = src_; r.dev_ = dev_; r.host_ = host_; r.base_ = base_; r.extent = e;
    int s = 1;
    for (int d = K - 1; d >= 0; d--) { r.stride_[d] = s; s *= e[d]; }
    r.retain();
    return r;
  }

  // the same data as elements of another type; a view of rank 1
  template <class V> array_view<V, 1> reinterpret_as() const {
    static_assert(N == 1, "reinterpret_as needs a view of rank 1");
    static_assert(sizeof(V) % sizeof(int) == 0 && sizeof(T) % sizeof(int) == 0, "reinterpret_as needs types of int-sized parts");
    static_assert(std::is_const<V>::value || !std::is_const<T>::value, "reinterpret_as cannot drop const");
    const size_t first = (size_t)base_ * sizeof(T), bytes = (size_t)extent.size() * sizeof(T);
#ifndef __NFCXX_SYCL_DEVICE__
    if (first % sizeof(V) || bytes % sizeof(V)) fail("amp: reinterpret_as does not divide the data into whole elements");
#endif
    typedef std::remove_const_t<V> W;
    array_view<V, 1> r{details::tag()};
    r.src_ = src_;
    r.dev_ = reinterpret_cast<W *>(const_cast<U *>(dev_));
    r.host_ = reinterpret_cast<W *>(const_cast<U *>(host_));
    r.base_ = (int)(first / sizeof(V));
    r.extent = ::Concurrency::extent<1>((int)(bytes / sizeof(V)));
    r.stride_[0] = 1;
    r.retain();
    return r;
  }

  template <class D> void copy_to(D &&dest) const { copy(*this, static_cast<D &&>(dest)); }

  T *data() const {
    static_assert(N == 1, "data() needs a view of rank 1");
    return &at(0);
  }

  // host only; the device pass compiles the program's host code too, so these are declared there with empty bodies
  void synchronize(access_type type = access_type_read) const {
#ifndef __NFCXX_SYCL_DEVICE__
    details::host_access(src_, !std::is_const<T>::value && type != access_type_read);
#endif
  }
  completion_future synchronize_async(access_type type = access_type_read) const { synchronize(type); return {}; }
  void synchronize_to(const accelerator_view &, access_type type = access_type_read) const { synchronize(type); }
  // the program changed the data source itself
  void refresh() const {
#ifndef __NFCXX_SYCL_DEVICE__
    std::lock_guard<std::recursive_mutex> lock(details::rt().mutex);
    src_->host_valid = true;
    src_->dev_valid = false;
#endif
  }
  // the kernel will overwrite it all: no upload. Only for the whole source; a part of it is left as it is.
  void discard_data() const {
    static_assert(!std::is_const<T>::value, "an array_view<const T> has no discard_data");
#ifndef __NFCXX_SYCL_DEVICE__
    std::lock_guard<std::recursive_mutex> lock(details::rt().mutex);
    if (base_ == 0 && extent.size() * sizeof(T) == src_->bytes && contiguous()) {
      src_->dev_valid = true;
      src_->host_valid = true;
    }
#endif
  }

 private:
  explicit array_view(details::tag) {}

  T *dev_ = nullptr;  // USM, found by a launch when it scans the closure
  T *host_ = nullptr;
  details::source *src_ = nullptr;
  int base_ = 0;       // of element (0, ..., 0) in the source, in elements
  int stride_[N] = {};

  static void fail(const char *what) {
#ifndef __NFCXX_SYCL_DEVICE__
    throw runtime_exception(what);
#else
    (void)what;
#endif
  }
  void init(U *host) {
#ifndef __NFCXX_SYCL_DEVICE__
    for (int d = 0; d < N; d++)
      if (extent[d] <= 0) fail("amp: an extent that is not positive");
    int s = 1;
    for (int d = N - 1; d >= 0; d--) { stride_[d] = s; s *= extent[d]; }
    size_t base = 0;
    const size_t bytes = (size_t)extent.size() * sizeof(T);
    if (host) {
      src_ = details::attach(host, bytes, base);
    } else {
      std::lock_guard<std::recursive_mutex> lock(details::rt().mutex);
      src_ = details::new_source(nullptr, bytes);
      src_->refs++;
    }
    if (base % sizeof(T)) fail("amp: an array_view not aligned with the data of another one");
    base_ = (int)(base / sizeof(T));
    dev_ = reinterpret_cast<U *>(src_->dev);
    host_ = reinterpret_cast<U *>(src_->host);
#else
    (void)host;
#endif
  }
  void copy_fields(const array_view &o) { dev_ = o.dev_; host_ = o.host_; src_ = o.src_; base_ = o.base_; for (int d = 0; d < N; d++) stride_[d] = o.stride_[d]; }
  template <class V> void copy_fields(const array_view<V, N> &o) {
    dev_ = o.dev_; host_ = o.host_; src_ = o.src_; base_ = o.base_;
    for (int d = 0; d < N; d++) stride_[d] = o.stride_[d];
  }
  void retain() const {
#ifndef __NFCXX_SYCL_DEVICE__
    details::retain(src_);
#endif
  }
  int linear(const index_t &i) const {
    int o = 0;
    for (int d = 0; d < N; d++) o += i[d] * stride_[d];
    return o;
  }
  bool contiguous() const {
    int s = 1;
    for (int d = N - 1; d >= 0; d--) { if (stride_[d] != s) return false; s *= extent[d]; }
    return true;
  }
  T &at(int off) const {
#ifdef __NFCXX_SYCL_DEVICE__
    return dev_[base_ + off];
#else
    if (details::in_kernel()) return dev_[base_ + off];
    details::host_access(src_, !std::is_const<T>::value);
    return host_[base_ + off];
#endif
  }
};

// ------------------------------------------------------------------------------------------------ array

template <class T, int N> class array {
  typedef ::Concurrency::extent<N> extent_t;
  typedef ::Concurrency::index<N> index_t;
  template <class, int> friend class array_view;

 public:
  static const int rank = N;
  typedef T value_type;
  extent_t extent;
  // the view the array was made on
  ::Concurrency::accelerator_view accelerator_view;
  ::Concurrency::accelerator_view get_accelerator_view() const { return accelerator_view; }

  explicit array(const extent_t &e) : extent(e), view_(e) { track(); }
  template <int M = N, std::enable_if_t<M == 1, int> = 0> explicit array(int e0) : array(extent_t(e0)) {}
  template <int M = N, std::enable_if_t<M == 2, int> = 0> array(int e0, int e1) : array(extent_t(e0, e1)) {}
  template <int M = N, std::enable_if_t<M == 3, int> = 0> array(int e0, int e1, int e2) : array(extent_t(e0, e1, e2)) {}
  template <class It, class = typename std::iterator_traits<It>::iterator_category> array(const extent_t &e, It first) : array(e) {
    It it = first;
    for (size_t k = 0; k < (size_t)e.size(); k++, ++it) view_.host_[k] = *it;
  }
  template <class It, class = typename std::iterator_traits<It>::iterator_category> array(const extent_t &e, It first, It last) : array(e) {
    size_t k = 0;
    for (It it = first; it != last && k < (size_t)e.size(); ++it, ++k) view_.host_[k] = *it;
  }
  template <class It, int M = N, std::enable_if_t<M == 1, int> = 0, class = typename std::iterator_traits<It>::iterator_category>
  array(int e0, It first) : array(extent_t(e0), first) {}
  template <class It, int M = N, std::enable_if_t<M == 1, int> = 0, class = typename std::iterator_traits<It>::iterator_category>
  array(int e0, It first, It last) : array(extent_t(e0), first, last) {}
  template <class It, int M = N, std::enable_if_t<M == 2, int> = 0, class = typename std::iterator_traits<It>::iterator_category>
  array(int e0, int e1, It first) : array(extent_t(e0, e1), first) {}
  // With an accelerator_view (and a second, associated one, for a staging array): there is one accelerator.
  array(const extent_t &e, const ::Concurrency::accelerator_view &v, access_type = access_type_auto) : array(e) { this->accelerator_view = v; }
  array(const extent_t &e, const ::Concurrency::accelerator_view &v, const ::Concurrency::accelerator_view &) : array(e, v) {}
  template <int M = N, std::enable_if_t<M == 1, int> = 0>
  array(int e0, const ::Concurrency::accelerator_view &v, access_type t = access_type_auto) : array(extent_t(e0), v, t) {}
  template <int M = N, std::enable_if_t<M == 2, int> = 0>
  array(int e0, int e1, const ::Concurrency::accelerator_view &v, access_type t = access_type_auto) : array(extent_t(e0, e1), v, t) {}
  template <int M = N, std::enable_if_t<M == 3, int> = 0>
  array(int e0, int e1, int e2, const ::Concurrency::accelerator_view &v, access_type t = access_type_auto)
      : array(extent_t(e0, e1, e2), v, t) {}
  template <class It, class = typename std::iterator_traits<It>::iterator_category>
  array(const extent_t &e, It first, const ::Concurrency::accelerator_view &v, access_type = access_type_auto) : array(e, first) {
    accelerator_view = v;
  }
  template <class It, class = typename std::iterator_traits<It>::iterator_category>
  array(const extent_t &e, It first, It last, const ::Concurrency::accelerator_view &v, access_type = access_type_auto) : array(e, first, last) {
    accelerator_view = v;
  }
  template <class It, int M = N, std::enable_if_t<M == 1, int> = 0, class = typename std::iterator_traits<It>::iterator_category>
  array(int e0, It first, It last, const ::Concurrency::accelerator_view &v) : array(extent_t(e0), first, last, v) {}
  array(const array_view<const T, N> &src, const ::Concurrency::accelerator_view &v, access_type = access_type_auto) : array(src) {
    accelerator_view = v;
  }
  explicit array(const array_view<const T, N> &src) : array(src.extent) { fill_from(src); }
  array(const array &o) : array(o.extent) { fill_from(array_view<const T, N>(o)); }
  array &operator=(const array &o) {
    if (this != &o) fill_from(array_view<const T, N>(o));
    return *this;
  }
#ifndef __NFCXX_SYCL_DEVICE__
  ~array() {
    details::runtime &r = details::rt();
    std::lock_guard<std::recursive_mutex> lock(r.mutex);
    for (size_t k = 0; k < r.arrays.size(); k++)
      if (r.arrays[k].first == reinterpret_cast<const char *>(this)) { r.arrays.erase(r.arrays.begin() + k); break; }
  }
#endif

  extent_t get_extent() const { return extent; }
  T &operator[](const index_t &i) { return view_[i]; }
  const T &operator[](const index_t &i) const { return view_[i]; }
  T &operator()(const index_t &i) { return view_[i]; }
  const T &operator()(const index_t &i) const { return view_[i]; }
  template <int M = N, std::enable_if_t<M == 2, int> = 0> T &operator()(int i0, int i1) { return view_(i0, i1); }
  template <int M = N, std::enable_if_t<M == 3, int> = 0> T &operator()(int i0, int i1, int i2) { return view_(i0, i1, i2); }
  decltype(auto) operator[](int i) { return view_[i]; }
  decltype(auto) operator()(int i) { return view_[i]; }
  array_view<T, N> section(const index_t &origin, const extent_t &e) { return view_.section(origin, e); }
  array_view<T, N> section(const index_t &origin) { return view_.section(origin); }
  array_view<T, N> section(const extent_t &e) { return view_.section(e); }
  array_view<const T, N> section(const index_t &origin, const extent_t &e) const { return const_view().section(origin, e); }
  array_view<const T, N> section(const index_t &origin) const { return const_view().section(origin); }
  array_view<const T, N> section(const extent_t &e) const { return const_view().section(e); }
  template <int M = N, std::enable_if_t<M == 1, int> = 0> array_view<T, N> section(int i0, int e0) {
    return view_.section(i0, e0);
  }
  template <int M = N, std::enable_if_t<M == 2, int> = 0> array_view<T, N> section(int i0, int i1, int e0, int e1) {
    return view_.section(i0, i1, e0, e1);
  }
  template <int M = N, std::enable_if_t<M == 3, int> = 0>
  array_view<T, N> section(int i0, int i1, int i2, int e0, int e1, int e2) { return view_.section(i0, i1, i2, e0, e1, e2); }
  template <int M = N, std::enable_if_t<M == 2, int> = 0> const T &operator()(int i0, int i1) const { return view_(i0, i1); }
  template <int M = N, std::enable_if_t<M == 3, int> = 0> const T &operator()(int i0, int i1, int i2) const {
    return view_(i0, i1, i2);
  }
  template <class D> void copy_to(D &&dest) const { copy(*this, static_cast<D &&>(dest)); }
  template <int K> array_view<T, K> view_as(const ::Concurrency::extent<K> &e) { return view_.view_as(e); }
  template <class V> array_view<V, 1> reinterpret_as() { return view_.template reinterpret_as<V>(); }
  // an array is contiguous at any rank
  T *data() { return &view_.at(0); }
  const T *data() const { return &view_.at(0); }
  operator std::vector<T>() const {
    std::vector<T> r(extent.size());
    for (size_t k = 0; k < r.size(); k++) r[k] = view_.at((int)k);
    return r;
  }

 private:
  array_view<T, N> view_;
  array_view<const T, N> const_view() const { return array_view<const T, N>(view_); }
  void track() {
#ifndef __NFCXX_SYCL_DEVICE__
    std::lock_guard<std::recursive_mutex> lock(details::rt().mutex);
    details::rt().arrays.push_back({reinterpret_cast<const char *>(this), sizeof(*this)});
#endif
  }
  template <class V> void fill_from(const array_view<V, N> &src);
};

template <class T, int N> array_view<T, N>::array_view(array<U, N> &a) : extent(a.extent) { copy_fields(a.view_); retain(); }
template <class T, int N>
template <class V, std::enable_if_t<std::is_const<V>::value, int>>
array_view<T, N>::array_view(const array<U, N> &a) : extent(a.extent) { copy_fields(a.view_); retain(); }

// ------------------------------------------------------------------------------------------------ copy

namespace details {
// calls f(index) for every element of e in row-major order
template <int N, class F> void for_each_index(const ::Concurrency::extent<N> &e, const F &f) {
  ::Concurrency::index<N> i;
  for (unsigned k = 0, n = e.size(); k < n; k++) {
    f(i);
    for (int d = N - 1; d >= 0 && ++i[d] == e[d]; d--) i[d] = 0;
  }
}
}  // namespace details

template <class T, int N> template <class V> void array<T, N>::fill_from(const array_view<V, N> &src) {
  details::for_each_index(extent, [&](const index_t &i) { view_[i] = src[i]; });
}

template <class S, class D, int N> void copy(const array_view<S, N> &src, const array_view<D, N> &dest) {
  if (src.extent != dest.extent) throw runtime_exception("amp: copy between different extents");
  details::for_each_index(src.extent, [&](const index<N> &i) { dest[i] = src[i]; });
}
template <class S, int N, class OutIt> void copy(const array_view<S, N> &src, OutIt dest) {
  details::for_each_index(src.extent, [&](const index<N> &i) { *dest = src[i]; ++dest; });
}
template <class InIt, class D, int N> void copy(InIt first, const array_view<D, N> &dest) {
  details::for_each_index(dest.extent, [&](const index<N> &i) { dest[i] = *first; ++first; });
}
template <class InIt, class D, int N> void copy(InIt first, InIt, const array_view<D, N> &dest) { copy(first, dest); }
template <class T, int N, class OutIt> void copy(const array<T, N> &src, OutIt dest) { copy(array_view<const T, N>(src), dest); }
template <class InIt, class T, int N> void copy(InIt first, array<T, N> &dest) { copy(first, array_view<T, N>(dest)); }
template <class InIt, class T, int N> void copy(InIt first, InIt, array<T, N> &dest) { copy(first, array_view<T, N>(dest)); }
template <class T, int N> void copy(const array<T, N> &src, array<T, N> &dest) { dest = src; }
template <class S, class T, int N> void copy(const array_view<S, N> &src, array<T, N> &dest) { copy(src, array_view<T, N>(dest)); }
template <class T, class D, int N> void copy(const array<T, N> &src, const array_view<D, N> &dest) {
  copy(array_view<const T, N>(src), dest);
}

// every copy is done when it returns
template <class... A> completion_future copy_async(A &&...a) {
  copy(static_cast<A &&>(a)...);
  return completion_future();
}

// ------------------------------------------------------------------------------------------------ parallel_for_each

namespace details {
// The SYCL kernel. A SYCL item is row-major like an AMP index; ranks above 3 run over a flat range.
template <int N, class F> struct kernel {
  ::Concurrency::extent<N> e;
  F f;
  void call(const ::Concurrency::index<N> &i) const {
#ifndef __NFCXX_SYCL_DEVICE__
    in_kernel() = true;
#endif
    f(i);
#ifndef __NFCXX_SYCL_DEVICE__
    in_kernel() = false;
#endif
  }
  template <class Item> void operator()(Item it) const {
    ::Concurrency::index<N> i;
    if constexpr (N <= 3) {
      for (int d = 0; d < N; d++) i[d] = (int)it.get_id(d);
    } else {
      unsigned lin = (unsigned)it.get_id(0);
      for (int d = N - 1; d >= 0; d--) { i[d] = (int)(lin % (unsigned)e[d]); lin /= (unsigned)e[d]; }
    }
    call(i);
  }
};
template <class F, int D0, int D1, int D2> struct tiled_kernel {
  F f;
  void operator()(sycl::nd_item<tiled_index<D0, D1, D2>::rank> it) const {
    const int N = tiled_index<D0, D1, D2>::rank;
    ::Concurrency::index<N> g, l, t;
    for (int d = 0; d < N; d++) {
      g[d] = (int)it.get_global_id(d);
      l[d] = (int)it.get_local_id(d);
      t[d] = (int)it.get_group(d);
    }
#ifndef __NFCXX_SYCL_DEVICE__
    // left set until the launch ends: other items of the tile are suspended inside f at a barrier
    in_kernel() = true;
#endif
    f(tiled_index<D0, D1, D2>(g, l, t));
  }
};
}  // namespace details

template <int D0, int D1, int D2, class F> void parallel_for_each(const tiled_extent<D0, D1, D2> &e, const F &f) {
  const int N = tiled_extent<D0, D1, D2>::rank;
  const extent<N> tile = e.get_tile_extent();
  for (int d = 0; d < N; d++) {
    if (e[d] <= 0) throw invalid_compute_domain("amp: parallel_for_each over an extent that is not positive");
    if (e[d] % tile[d]) throw invalid_compute_domain("amp: the tiles do not divide the extent (use pad() or truncate())");
  }
  details::tiled_kernel<F, D0, D1, D2> k{f};
#ifndef __NFCXX_SYCL_DEVICE__
  std::lock_guard<std::recursive_mutex> lock(details::rt().mutex);
  details::launch launching(&k, sizeof(k));
  sycl::queue &q = details::rt().queue;
#else
  sycl::queue q;
#endif
  if constexpr (N == 1) q.parallel_for(sycl::nd_range<1>(sycl::range<1>(e[0]), sycl::range<1>(D0)), k).wait();
  else if constexpr (N == 2)
    q.parallel_for(sycl::nd_range<2>(sycl::range<2>(e[0], e[1]), sycl::range<2>(D0, D1)), k).wait();
  else
    q.parallel_for(sycl::nd_range<3>(sycl::range<3>(e[0], e[1], e[2]), sycl::range<3>(D0, D1, D2)), k).wait();
#ifndef __NFCXX_SYCL_DEVICE__
  details::in_kernel() = false;
#endif
}
template <int D0, int D1, int D2, class F>
void parallel_for_each(const accelerator_view &, const tiled_extent<D0, D1, D2> &e, const F &f) {
  parallel_for_each(e, f);
}

template <int N, class F> void parallel_for_each(const extent<N> &e, const F &f) {
  for (int d = 0; d < N; d++)
    if (e[d] <= 0) throw invalid_compute_domain("amp: parallel_for_each over an extent that is not positive");
  details::kernel<N, F> k{e, f};
#ifndef __NFCXX_SYCL_DEVICE__
  std::lock_guard<std::recursive_mutex> lock(details::rt().mutex);
  details::launch launching(&k, sizeof(k));
  sycl::queue &q = details::rt().queue;
#else
  sycl::queue q;
#endif
  if constexpr (N == 1) q.parallel_for(sycl::range<1>(e[0]), k).wait();
  else if constexpr (N == 2) q.parallel_for(sycl::range<2>(e[0], e[1]), k).wait();
  else if constexpr (N == 3) q.parallel_for(sycl::range<3>(e[0], e[1], e[2]), k).wait();
  else q.parallel_for(sycl::range<1>(e.size()), k).wait();
}
template <int N, class F> void parallel_for_each(const accelerator_view &, const extent<N> &e, const F &f) {
  parallel_for_each(e, f);
}

// ------------------------------------------------------------------------------------------------ atomics

#define NFCXX_AMP_ATOMIC(T)                                                                                      \
  inline T atomic_fetch_add(T *p, T v) { return sycl::atomic_ref<T>(*p).fetch_add(v); }                          \
  inline T atomic_fetch_sub(T *p, T v) { return sycl::atomic_ref<T>(*p).fetch_sub(v); }                          \
  inline T atomic_fetch_max(T *p, T v) { return sycl::atomic_ref<T>(*p).fetch_max(v); }                          \
  inline T atomic_fetch_min(T *p, T v) { return sycl::atomic_ref<T>(*p).fetch_min(v); }                          \
  inline T atomic_fetch_and(T *p, T v) { return sycl::atomic_ref<T>(*p).fetch_and(v); }                          \
  inline T atomic_fetch_or(T *p, T v) { return sycl::atomic_ref<T>(*p).fetch_or(v); }                            \
  inline T atomic_fetch_xor(T *p, T v) { return sycl::atomic_ref<T>(*p).fetch_xor(v); }                          \
  inline T atomic_fetch_inc(T *p) { return sycl::atomic_ref<T>(*p).fetch_add(1); }                               \
  inline T atomic_fetch_dec(T *p) { return sycl::atomic_ref<T>(*p).fetch_sub(1); }                               \
  inline T atomic_exchange(T *p, T v) { return sycl::atomic_ref<T>(*p).exchange(v); }                            \
  inline bool atomic_compare_exchange(T *p, T *expected, T desired) {                                            \
    return sycl::atomic_ref<T>(*p).compare_exchange_strong(*expected, desired);                                  \
  }
NFCXX_AMP_ATOMIC(int)
NFCXX_AMP_ATOMIC(unsigned)
#undef NFCXX_AMP_ATOMIC
inline float atomic_exchange(float *p, float v) { return sycl::atomic_ref<float>(*p).exchange(v); }

// ------------------------------------------------------------------------------------------------ math

// Vulkan promises only an absolute accuracy for log near 1 and for sinh and tanh near 0 (lavapipe: sinh(1e-30) is -3e-8),
// and has no expm1 or log1p: those ranges are computed here.
namespace details {
// log(1 + t) for -0.5 <= t <= 0.5, as 2 atanh(t / (2 + t))
inline float lg1p(float t) {
  const float s = t / (2.0f + t), z = s * s;
  return s * (2.0f + z * (0.666666667f + z * (0.4f + z * (0.285714286f + z * (0.222222222f + z * (0.181818182f +
         z * (0.153846154f + z * 0.133333333f)))))));
}
inline bool near_one(float x) restrict(amp) { return x >= 0.5f && x <= 2.0f; }
inline float log_(float x) restrict(amp) { return near_one(x) ? lg1p(x - 1.0f) : sycl::log(x); }
inline float log2_(float x) restrict(amp) { return near_one(x) ? lg1p(x - 1.0f) * 1.44269504f : sycl::log2(x); }
inline float log1p_(float x) restrict(amp) { return x >= -0.5f && x <= 1.0f ? lg1p(x) : sycl::log(1.0f + x); }
inline float expm1_(float x) restrict(amp) {
  if (!(sycl::fabs(x) < 0.5f)) return sycl::exp(x) - 1.0f;
  return x * (1.0f + x * (0.5f + x * (0.166666667f + x * (0.0416666667f + x * (0.00833333333f + x * (0.00138888889f +
         x * (0.000198412698f + x * 0.0000248015873f)))))));
}
inline float sinh_(float x) restrict(amp) {
  if (!(sycl::fabs(x) < 0.5f)) return sycl::sinh(x);
  const float z = x * x;
  return x + x * z * (0.166666667f + z * (0.00833333333f + z * (0.000198412698f + z * 0.00000275573192f)));
}
inline float tanh_(float x) restrict(amp) {
  if (!(sycl::fabs(x) < 0.5f)) return sycl::tanh(x);
  const float e = expm1_(2.0f * x);
  return e / (e + 2.0f);
}
}  // namespace details

// the float functions of <amp_math.h>; both namespaces give the same results here
#define NFCXX_AMP_MATH1(n) \
  inline float n(float x) restrict(amp) { return sycl::n(x); } inline float n##f(float x) restrict(amp) { return sycl::n(x); }
#define NFCXX_AMP_MATH_OWN(n) \
  inline float n(float x) restrict(amp) { return details::n##_(x); } inline float n##f(float x) restrict(amp) { return n(x); }
#define NFCXX_AMP_MATH2(n) \
  inline float n(float x, float y) restrict(amp) { return sycl::n(x, y); } \
  inline float n##f(float x, float y) restrict(amp) { return sycl::n(x, y); }
#define NFCXX_AMP_MATH                                                                                       \
  NFCXX_AMP_MATH1(sqrt) NFCXX_AMP_MATH1(rsqrt) NFCXX_AMP_MATH1(exp) NFCXX_AMP_MATH1(exp2)                   \
  NFCXX_AMP_MATH_OWN(log) NFCXX_AMP_MATH_OWN(log2) NFCXX_AMP_MATH1(sin) NFCXX_AMP_MATH1(cos)                      \
  NFCXX_AMP_MATH1(tan) NFCXX_AMP_MATH1(asin) NFCXX_AMP_MATH1(acos) NFCXX_AMP_MATH1(atan)                    \
  NFCXX_AMP_MATH_OWN(sinh) NFCXX_AMP_MATH1(cosh) NFCXX_AMP_MATH_OWN(tanh) NFCXX_AMP_MATH1(fabs)                   \
  NFCXX_AMP_MATH1(floor) NFCXX_AMP_MATH1(ceil) NFCXX_AMP_MATH1(round) NFCXX_AMP_MATH1(trunc)                \
  NFCXX_AMP_MATH2(pow) NFCXX_AMP_MATH2(atan2) NFCXX_AMP_MATH2(fmod) NFCXX_AMP_MATH2(fmin)                   \
  NFCXX_AMP_MATH2(fmax)
namespace fast_math { NFCXX_AMP_MATH }
namespace precise_math { NFCXX_AMP_MATH }
#undef NFCXX_AMP_MATH
#undef NFCXX_AMP_MATH1
#undef NFCXX_AMP_MATH_OWN
#undef NFCXX_AMP_MATH2

// ------------------------------------------------------------------------------------------------ direct3d intrinsics

// HLSL's intrinsics. Missing: noise (HLSL no longer has it either) and direct3d_printf and friends.
namespace direct3d {
inline float abs(float x) restrict(amp) { return sycl::fabs(x); }
inline int abs(int x) restrict(amp) { return x < 0 ? (int)(0u - (unsigned)x) : x; }
inline float clamp(float x, float lo, float hi) restrict(amp) { return x < lo ? lo : x > hi ? hi : x; }
inline int clamp(int x, int lo, int hi) restrict(amp) { return x < lo ? lo : x > hi ? hi : x; }
inline int imax(int a, int b) restrict(amp) { return a > b ? a : b; }
inline int imin(int a, int b) restrict(amp) { return a < b ? a : b; }
inline unsigned umax(unsigned a, unsigned b) restrict(amp) { return a > b ? a : b; }
inline unsigned umin(unsigned a, unsigned b) restrict(amp) { return a < b ? a : b; }
inline float mad(float x, float y, float z) restrict(amp) { return x * y + z; }
inline int mad(int x, int y, int z) restrict(amp) { return x * y + z; }
inline unsigned mad(unsigned x, unsigned y, unsigned z) restrict(amp) { return x * y + z; }
inline float radians(float degrees) restrict(amp) { return degrees * 0.01745329251994f; }
inline float rcp(float x) restrict(amp) { return 1.0f / x; }
inline float saturate(float x) restrict(amp) { return x > 1.0f ? 1.0f : x > 0.0f ? x : 0.0f; }
inline int sign(float x) restrict(amp) { return (x > 0.0f) - (x < 0.0f); }
inline int sign(int x) restrict(amp) { return (x > 0) - (x < 0); }
inline float step(float edge, float x) restrict(amp) { return x >= edge ? 1.0f : 0.0f; }
inline float smoothstep(float lo, float hi, float x) restrict(amp) {
  const float t = saturate((x - lo) / (hi - lo));
  return t * t * (3.0f - 2.0f * t);
}
inline unsigned countbits(unsigned x) restrict(amp) {
  x -= (x >> 1) & 0x55555555u;
  x = (x & 0x33333333u) + ((x >> 2) & 0x33333333u);
  return (((x + (x >> 4)) & 0x0f0f0f0fu) * 0x01010101u) >> 24;
}
inline unsigned reversebits(unsigned x) restrict(amp) {
  x = ((x >> 1) & 0x55555555u) | ((x & 0x55555555u) << 1);
  x = ((x >> 2) & 0x33333333u) | ((x & 0x33333333u) << 2);
  x = ((x >> 4) & 0x0f0f0f0fu) | ((x & 0x0f0f0f0fu) << 4);
  x = ((x >> 8) & 0x00ff00ffu) | ((x & 0x00ff00ffu) << 8);
  return (x >> 16) | (x << 16);
}
// the position of the highest or lowest bit that is set (of a negative int, the highest that is clear); -1 for none
inline int firstbithigh(unsigned x) restrict(amp) {
  int n = -1;
  for (; x; x >>= 1) n++;
  return n;
}
inline int firstbithigh(int x) restrict(amp) { return firstbithigh((unsigned)(x < 0 ? ~x : x)); }
inline int firstbitlow(unsigned x) restrict(amp) { return x ? (int)countbits((x & (0u - x)) - 1u) : -1; }
inline int firstbitlow(int x) restrict(amp) { return firstbitlow((unsigned)x); }
}  // namespace direct3d

}  // namespace Concurrency

namespace concurrency = Concurrency;

#endif
