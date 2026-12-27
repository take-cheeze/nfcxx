// C++ AMP's <amp_graphics.h> over <amp.h> (docs/notes/amp.md): short vectors, texture, texture_view and
// writeonly_texture_view. A texture is a buffer of 32-bit words, ceil(channels * bits / 32) to a texel, so it moves to and
// from the accelerator as an array_view does; copy() packs the texels tightly, as AMP does.
// Not supported: sampler and sample(), mipmaps, staging textures, 16-bit floats, Direct3D interop.
#ifndef NFCXX_AMP_GRAPHICS_H
#define NFCXX_AMP_GRAPHICS_H

#include <amp.h>
#include <amp_short_vectors.h>
#ifdef __GNUC__
#pragma GCC system_header
#endif

namespace Concurrency {
namespace graphics {

namespace details {
using uint = ::Concurrency::graphics::uint;

enum scalar_kind { kind_int, kind_uint, kind_float, kind_double, kind_norm, kind_unorm };
template <class S> struct kind_of;
template <> struct kind_of<int> { static const scalar_kind k = kind_int; };
template <> struct kind_of<uint> { static const scalar_kind k = kind_uint; };
template <> struct kind_of<float> { static const scalar_kind k = kind_float; };
template <> struct kind_of<double> { static const scalar_kind k = kind_double; };
template <> struct kind_of<norm> { static const scalar_kind k = kind_norm; };
template <> struct kind_of<unorm> { static const scalar_kind k = kind_unorm; };

// a texel type: its scalar and channels
template <class T> struct texel {
  typedef typename short_vector_traits<T>::value_type scalar;
  static const int size = short_vector_traits<T>::size;
  static const scalar_kind kind = kind_of<scalar>::k;
  static const bool normalized = kind == kind_norm || kind == kind_unorm;
};

union float_word { float f; uint u; };
union double_words { double d; uint u[2]; };

// one scalar of `bits` bits, in the low bits of a word
template <class S> inline uint encode(S s, int bits) {
  const uint mask = bits >= 32 ? 0xffffffffu : (1u << bits) - 1u;
  if constexpr (kind_of<S>::k == kind_float) {
    float_word w; w.f = s; return w.u;
  } else if constexpr (kind_of<S>::k == kind_unorm) {
    return (uint)((float)s * (float)mask + 0.5f);
  } else if constexpr (kind_of<S>::k == kind_norm) {
    const float v = (float)s * (float)(mask >> 1);
    return (uint)(int)(v < 0 ? v - 0.5f : v + 0.5f) & mask;
  } else if constexpr (kind_of<S>::k == kind_uint) {
    return s > mask ? mask : (uint)s;
  } else {
    const int hi = (int)(mask >> 1);
    const int lo = -hi - 1;
    return (uint)(s > hi ? hi : s < lo ? lo : (int)s) & mask;
  }
}
template <class S> inline S decode(uint u, int bits) {
  const uint mask = bits >= 32 ? 0xffffffffu : (1u << bits) - 1u;
  if constexpr (kind_of<S>::k == kind_float) {
    float_word w; w.u = u; return w.f;
  } else if constexpr (kind_of<S>::k == kind_unorm) {
    return S((float)u / (float)mask);
  } else if constexpr (kind_of<S>::k == kind_uint) {
    return u;
  } else {
    const int i = bits >= 32 ? (int)u : (int)(u << (32 - bits)) >> (32 - bits);
    if constexpr (kind_of<S>::k == kind_norm) {
      return S((float)i / (float)(mask >> 1));  // the constructor clamps the most negative value to -1
    } else {
      return i;
    }
  }
}

template <class T> inline int words_per_texel(int bits) { return (texel<T>::size * bits + 31) / 32; }

template <class T> inline T load(const uint *w, int bits) {
  typedef typename texel<T>::scalar S;
  const int n = texel<T>::size;
  S c[n];
  if constexpr (texel<T>::kind == kind_double) {
    for (int k = 0; k < n; k++) { double_words d; d.u[0] = w[2 * k]; d.u[1] = w[2 * k + 1]; c[k] = d.d; }
  } else {
    const uint mask = bits >= 32 ? 0xffffffffu : (1u << bits) - 1u;
    for (int k = 0; k < n; k++) c[k] = decode<S>((w[k * bits / 32] >> (k * bits % 32)) & mask, bits);
  }
  if constexpr (n == 1) return c[0];
  else if constexpr (n == 2) return T(c[0], c[1]);
  else if constexpr (n == 3) return T(c[0], c[1], c[2]);
  else return T(c[0], c[1], c[2], c[3]);
}

template <class T> inline void store(uint *w, int bits, const T &v) {
  typedef typename texel<T>::scalar S;
  const int n = texel<T>::size;
  S c[n];
  if constexpr (n == 1) c[0] = v;
  else for (int k = 0; k < n; k++) c[k] = S(v[k]);
  if constexpr (texel<T>::kind == kind_double) {
    for (int k = 0; k < n; k++) { double_words d; d.d = c[k]; w[2 * k] = d.u[0]; w[2 * k + 1] = d.u[1]; }
  } else {
    uint word = 0;
    for (int k = 0; k < n; k++) {
      word |= encode<S>(c[k], bits) << (k * bits % 32);
      if (k == n - 1 || (k + 1) * bits % 32 == 0) {
        w[k * bits / 32] = word;
        word = 0;
      }
    }
  }
}

// what a texture and its views hold: the words and the shape
template <class T, int N> struct storage {
  array_view<uint, 1> words;
  int bits;

  int linear(const index<N> &i, const extent<N> &e) const {
    int o = 0;
    for (int d = 0; d < N; d++) o = o * e[d] + i[d];
    return o * words_per_texel<T>(bits);
  }
  T get(const index<N> &i, const extent<N> &e) const { return load<T>(&words[index<1>(linear(i, e))], bits); }
  void set(const index<N> &i, const extent<N> &e, const T &v) const { store<T>(&words[index<1>(linear(i, e))], bits, v); }
};

template <class T> inline int check_bits(int bits) {
  typedef texel<T> X;
  int b = bits;
  if (b == 0) {
    if (X::normalized) throw runtime_exception("amp: a norm or unorm texture needs bits_per_scalar_element");
    b = X::kind == kind_double ? 64 : 32;
  }
  const bool ok = X::kind == kind_double ? b == 64
                  : X::kind == kind_float ? b == 32
                  : X::normalized ? b == 8 || b == 16 : b == 8 || b == 16 || b == 32;
  if (!ok) throw runtime_exception("amp: this bits_per_scalar_element is not supported for the texel type");
  return b;
}
}  // namespace details

template <class T, int N = 1> class texture {
  typedef ::Concurrency::extent<N> extent_t;
  typedef ::Concurrency::index<N> index_t;
  typedef details::texel<T> X;

 public:
  static const int rank = N;
  typedef T value_type;
  typedef typename X::scalar scalar_type;

  extent_t extent;

  explicit texture(const extent_t &e, unsigned bits = 0, const accelerator_view & = accelerator().get_default_view())
      : extent(e), data_{make_words(e, bits), details::check_bits<T>((int)bits)} { track(); }
  texture(const extent_t &e, const accelerator_view &av) : texture(e, 0u, av) {}
  template <int M = N, std::enable_if_t<M == 1, int> = 0>
  explicit texture(int e0, unsigned bits = 0, const accelerator_view &av = accelerator().get_default_view())
      : texture(extent_t(e0), bits, av) {}
  template <int M = N, std::enable_if_t<M == 2, int> = 0>
  texture(int e0, int e1, unsigned bits = 0, const accelerator_view &av = accelerator().get_default_view())
      : texture(extent_t(e0, e1), bits, av) {}
  template <int M = N, std::enable_if_t<M == 3, int> = 0>
  texture(int e0, int e1, int e2, unsigned bits = 0, const accelerator_view &av = accelerator().get_default_view())
      : texture(extent_t(e0, e1, e2), bits, av) {}
  // from packed texel data
  texture(const extent_t &e, const void *src, unsigned src_bytes, unsigned bits,
          const accelerator_view &av = accelerator().get_default_view())
      : texture(e, bits, av) { from_bytes(src, src_bytes); }
  // from values
  template <class It, class = typename std::iterator_traits<It>::iterator_category>
  texture(const extent_t &e, It first, It last, unsigned bits = 0, const accelerator_view &av = accelerator().get_default_view())
      : texture(e, bits, av) {
    It it = first;
    ::Concurrency::details::for_each_index(extent, [&](const index_t &i) {
      if (it != last) { data_.set(i, extent, *it); ++it; }
    });
  }
  texture(const texture &) = delete;
  texture &operator=(const texture &) = delete;
#ifndef __NFCXX_SYCL_DEVICE__
  ~texture() {
    ::Concurrency::details::runtime &r = ::Concurrency::details::rt();
    std::lock_guard<std::recursive_mutex> lock(r.mutex);
    for (size_t k = 0; k < r.arrays.size(); k++)
      if (r.arrays[k].first == reinterpret_cast<const char *>(this)) { r.arrays.erase(r.arrays.begin() + k); break; }
  }
#endif

  extent_t get_extent() const { return extent; }
  unsigned get_bits_per_scalar_element() const { return (unsigned)data_.bits; }
  unsigned get_data_length() const { return extent.size() * (unsigned)(X::size * data_.bits / 8); }

  T operator[](const index_t &i) const { return data_.get(i, extent); }
  T operator()(const index_t &i) const { return data_.get(i, extent); }
  T get(const index_t &i) const { return data_.get(i, extent); }
  template <int M = N, std::enable_if_t<M == 1, int> = 0> T operator[](int i) const { return get(index_t(i)); }
  template <int M = N, std::enable_if_t<M == 2, int> = 0> T operator()(int i0, int i1) const { return get(index_t(i0, i1)); }
  template <int M = N, std::enable_if_t<M == 3, int> = 0> T operator()(int i0, int i1, int i2) const {
    return get(index_t(i0, i1, i2));
  }
  void set(const index_t &i, const T &v) { data_.set(i, extent, v); }

  // packed texels, host only
  void to_bytes(void *dst, unsigned bytes) const {
    if (bytes < get_data_length()) throw runtime_exception("amp: the destination is smaller than the texture");
    pack<true>(dst, nullptr);
  }
  void from_bytes(const void *src, unsigned bytes) {
    if (bytes < get_data_length()) throw runtime_exception("amp: the source is smaller than the texture");
    pack<false>(nullptr, src);
  }

 private:
  template <class, int> friend class texture_view;
  details::storage<T, N> data_;

  static array_view<uint, 1> make_words(const extent_t &e, unsigned bits) {
    array_view<uint, 1> w(::Concurrency::extent<1>((int)(e.size() * (unsigned)details::words_per_texel<T>(
                                                             details::check_bits<T>((int)bits)))));
    return w;
  }
  template <bool Out> void pack(void *dst, const void *src) const {
    const size_t tb = (size_t)(X::size * data_.bits / 8), wb = 4 * (size_t)details::words_per_texel<T>(data_.bits);
    const size_t n = extent.size();
    for (size_t k = 0; k < n; k++) {
      if constexpr (Out) {
        const uint w[8] = {word(k, 0), word(k, 1), word(k, 2), word(k, 3), word(k, 4), word(k, 5), word(k, 6), word(k, 7)};
        std::memcpy(static_cast<char *>(dst) + k * tb, w, tb);
      } else {
        uint w[8] = {0};
        std::memcpy(w, static_cast<const char *>(src) + k * tb, tb);
        for (size_t j = 0; j < wb / 4; j++) data_.words[::Concurrency::index<1>((int)(k * (wb / 4) + j))] = w[j];
      }
    }
  }
  uint word(size_t k, size_t j) const {
    const size_t n = (size_t)details::words_per_texel<T>(data_.bits);
    return j < n ? data_.words[::Concurrency::index<1>((int)(k * n + j))] : 0;
  }
  void track() {
#ifndef __NFCXX_SYCL_DEVICE__
    // as an array: a kernel cannot capture a texture by reference
    std::lock_guard<std::recursive_mutex> lock(::Concurrency::details::rt().mutex);
    ::Concurrency::details::rt().arrays.push_back({reinterpret_cast<const char *>(this), sizeof(*this)});
#endif
  }
};

// a view of a texture's data; kernels capture it by value. set() is const, as in AMP.
template <class T, int N = 1> class texture_view {
  typedef ::Concurrency::extent<N> extent_t;
  typedef ::Concurrency::index<N> index_t;

 public:
  static const int rank = N;
  typedef T value_type;
  extent_t extent;

  texture_view(texture<T, N> &t, unsigned /*mip_level*/ = 0) : extent(t.extent), data_(t.data_) {}
  extent_t get_extent() const { return extent; }
  unsigned get_bits_per_scalar_element() const { return (unsigned)data_.bits; }
  unsigned get_data_length() const { return extent.size() * (unsigned)(details::texel<T>::size * data_.bits / 8); }

  T operator[](const index_t &i) const { return data_.get(i, extent); }
  T operator()(const index_t &i) const { return data_.get(i, extent); }
  T get(const index_t &i, unsigned /*mip_level*/ = 0) const { return data_.get(i, extent); }
  template <int M = N, std::enable_if_t<M == 2, int> = 0> T operator()(int i0, int i1) const { return get(index_t(i0, i1)); }
  template <int M = N, std::enable_if_t<M == 3, int> = 0> T operator()(int i0, int i1, int i2) const {
    return get(index_t(i0, i1, i2));
  }
  void set(const index_t &i, const T &v) const { data_.set(i, extent, v); }
  void synchronize() const { data_.words.synchronize(); }

 private:
  template <class, int> friend class texture_view;
  details::storage<T, N> data_;
};

template <class T, int N> class texture_view<const T, N> {
  typedef ::Concurrency::extent<N> extent_t;
  typedef ::Concurrency::index<N> index_t;

 public:
  static const int rank = N;
  typedef const T value_type;
  extent_t extent;

  texture_view(const texture<T, N> &t, unsigned /*mip_level*/ = 0) : extent(t.extent), data_(t.data_) {}
  texture_view(const texture_view<T, N> &v) : extent(v.extent), data_(v.data_) {}
  extent_t get_extent() const { return extent; }
  unsigned get_bits_per_scalar_element() const { return (unsigned)data_.bits; }

  T operator[](const index_t &i) const { return data_.get(i, extent); }
  T operator()(const index_t &i) const { return data_.get(i, extent); }
  T get(const index_t &i, unsigned /*mip_level*/ = 0) const { return data_.get(i, extent); }
  template <int M = N, std::enable_if_t<M == 2, int> = 0> T operator()(int i0, int i1) const { return get(index_t(i0, i1)); }
  template <int M = N, std::enable_if_t<M == 3, int> = 0> T operator()(int i0, int i1, int i2) const {
    return get(index_t(i0, i1, i2));
  }

 private:
  details::storage<T, N> data_;
};

template <class T, int N = 1> class writeonly_texture_view {
 public:
  static const int rank = N;
  typedef T value_type;
  ::Concurrency::extent<N> extent;
  writeonly_texture_view(texture<T, N> &t) : extent(t.extent), view_(t) {}
  void set(const ::Concurrency::index<N> &i, const T &v) const { view_.set(i, v); }

 private:
  texture_view<T, N> view_;
};

template <class T, int N> void copy(const texture<T, N> &src, void *dst, unsigned dst_bytes) { src.to_bytes(dst, dst_bytes); }
template <class T, int N> void copy(const void *src, unsigned src_bytes, texture<T, N> &dst) { dst.from_bytes(src, src_bytes); }
template <class T, int N, class OutIt, class = typename std::iterator_traits<OutIt>::iterator_category>
void copy(const texture<T, N> &src, OutIt dst) {
  ::Concurrency::details::for_each_index(src.extent, [&](const ::Concurrency::index<N> &i) { *dst = src.get(i); ++dst; });
}
template <class InIt, class T, int N, class = typename std::iterator_traits<InIt>::iterator_category>
void copy(InIt first, InIt last, texture<T, N> &dst) {
  ::Concurrency::details::for_each_index(dst.extent, [&](const ::Concurrency::index<N> &i) {
    if (first != last) { dst.set(i, *first); ++first; }
  });
}

}  // namespace graphics
}  // namespace Concurrency

#endif
