// C++ AMP's <amp_graphics.h> over <amp.h> (docs/notes/amp.md): short vectors, texture, texture_view and
// writeonly_texture_view. A texture is a buffer of 32-bit words, ceil(channels * bits / 32) to a texel, so it moves to and
// from the accelerator as an array_view does; copy() packs the texels tightly, as AMP does.
// Not supported: mipmaps, staging textures, 16-bit floats, Direct3D interop.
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

}  // namespace details

enum filter_mode { filter_point, filter_linear, filter_unknown };
enum address_mode { address_wrap, address_mirror, address_clamp, address_border, address_unknown };

// how texture_view<const T, N>::sample reads between and outside texels; kernels capture it by value
class sampler {
 public:
  sampler() = default;
  sampler(filter_mode filter) : filter_(filter) {}
  sampler(address_mode address, const float_4 &border = float_4()) : address_(address), border_(border) {}
  sampler(filter_mode filter, address_mode address, const float_4 &border = float_4())
      : filter_(filter), address_(address), border_(border) {}
  filter_mode get_filter_mode() const { return filter_; }
  address_mode get_address_mode() const { return address_; }
  float_4 get_border_color() const { return border_; }

 private:
  filter_mode filter_ = filter_linear;
  address_mode address_ = address_clamp;
  float_4 border_;
};

namespace details {
// texture coordinates are normalized, and x goes along the least significant dimension
template <int N> struct coordinates { typedef typename short_vector<float, N>::type type; };
template <int N> inline float coordinate(const typename coordinates<N>::type &c, int d) {
  if constexpr (N == 1) return c;
  else return c[N - 1 - d];
}

// the texel that stands for position i of n; -1 for the border color
inline int address(int i, int n, address_mode mode) {
  if (mode == address_wrap) { const int r = i % n; return r < 0 ? r + n : r; }
  if (mode == address_mirror) {
    int r = i % (2 * n);
    if (r < 0) r += 2 * n;
    return r < n ? r : 2 * n - 1 - r;
  }
  if (mode == address_border && (i < 0 || i >= n)) return -1;
  return i < 0 ? 0 : i >= n ? n - 1 : i;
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

  // the channels, as floats, of the texel at position p: the border color outside a texture sampled with address_border
  void fetch(const int *p, const extent<N> &e, const sampler &s, float *out) const {
    const int n = texel<T>::size;
    index<N> i;
    bool inside = true;
    for (int d = 0; d < N; d++) {
      i[d] = address(p[d], e[d], s.get_address_mode());
      if (i[d] < 0) inside = false;
    }
    if (!inside) {
      const float_4 border = s.get_border_color();
      for (int k = 0; k < n; k++) out[k] = border[k];
      return;
    }
    const T v = get(i, e);
    if constexpr (n == 1) out[0] = (float)v;
    else for (int k = 0; k < n; k++) out[k] = (float)v[k];
  }

  T sample(const sampler &s, const typename coordinates<N>::type &c, const extent<N> &e) const {
    typedef typename texel<T>::scalar S;
    static_assert(texel<T>::kind == kind_float || texel<T>::normalized, "sample needs a float, norm or unorm texture");
    const int n = texel<T>::size;
    const bool linear_filter = s.get_filter_mode() == filter_linear;
    int low[N];
    float weight[N];
    for (int d = 0; d < N; d++) {
      const float t = coordinate<N>(c, d) * (float)e[d] - (linear_filter ? 0.5f : 0.0f);
      const float f = sycl::floor(t);
      low[d] = (int)f;
      weight[d] = linear_filter ? t - f : 0.0f;
    }
    float sum[4];
    for (int k = 0; k < 4; k++) sum[k] = 0.0f;
    for (int corner = 0; corner < (linear_filter ? 1 << N : 1); corner++) {
      int p[N];
      float w = 1.0f;
      for (int d = 0; d < N; d++) {
        const int up = (corner >> d) & 1;
        p[d] = low[d] + up;
        w *= up ? weight[d] : 1.0f - weight[d];
      }
      float v[4];
      fetch(p, e, s, v);
      for (int k = 0; k < n; k++) sum[k] += w * v[k];
    }
    if constexpr (n == 1) return S(sum[0]);
    else if constexpr (n == 2) return T(S(sum[0]), S(sum[1]));
    else if constexpr (n == 3) return T(S(sum[0]), S(sum[1]), S(sum[2]));
    else return T(S(sum[0]), S(sum[1]), S(sum[2]), S(sum[3]));
  }

  // the four texels linear filtering would blend, one channel of each: at (x, y) offsets (0,1), (1,1), (1,0) and (0,0)
  typename short_vector<typename texel<T>::scalar, 4>::type gather(const sampler &s, const float_2 &c, const extent<N> &e,
                                                                   int channel) const {
    static_assert(N == 2, "gather needs a texture of rank 2");
    static_assert(texel<T>::kind == kind_float || texel<T>::normalized, "gather needs a float, norm or unorm texture");
    typedef typename texel<T>::scalar S;
    const int row = (int)sycl::floor(c.y * (float)e[0] - 0.5f), col = (int)sycl::floor(c.x * (float)e[1] - 0.5f);
    float r[4];
    for (int k = 0; k < 4; k++) {
      const int p[2] = {row + (k < 2 ? 1 : 0), col + (k == 1 || k == 2 ? 1 : 0)};
      float v[4];
      for (int j = 0; j < 4; j++) v[j] = 0.0f;
      fetch(p, e, s, v);
      r[k] = v[channel];
    }
    return typename short_vector<S, 4>::type(S(r[0]), S(r[1]), S(r[2]), S(r[3]));
  }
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


  typedef typename details::coordinates<N>::type coordinates_type;
  // only the base level: there are no mipmaps
  T sample(const sampler &s, const coordinates_type &c, float /*level*/ = 0.0f) const { return data_.sample(s, c, extent); }
  template <filter_mode Filter = filter_linear, address_mode Address = address_clamp>
  T sample(const coordinates_type &c, float /*level*/ = 0.0f) const { return data_.sample(sampler(Filter, Address), c, extent); }
#define NFCXX_AMP_GATHER(name, channel)                                                                            \
  typename short_vector<typename details::texel<T>::scalar, 4>::type name(const sampler &s, const float_2 &c) const { \
    static_assert(channel < details::texel<T>::size, "the texture has no such channel");                           \
    return data_.gather(s, c, extent, channel);                                                                   \
  }                                                                                                                \
  template <address_mode Address = address_clamp>                                                                  \
  typename short_vector<typename details::texel<T>::scalar, 4>::type name(const float_2 &c) const {                \
    return name(sampler(filter_point, Address), c);                                                                \
  }
  NFCXX_AMP_GATHER(gather_red, 0)
  NFCXX_AMP_GATHER(gather_green, 1)
  NFCXX_AMP_GATHER(gather_blue, 2)
  NFCXX_AMP_GATHER(gather_alpha, 3)
#undef NFCXX_AMP_GATHER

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
