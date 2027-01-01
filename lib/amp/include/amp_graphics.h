// C++ AMP's <amp_graphics.h> over <amp.h> (docs/notes/amp.md): short vectors, texture, texture_view and
// writeonly_texture_view. A texture is a buffer of 32-bit words, ceil(channels * bits / 32) to a texel, one mipmap level
// after another, so it moves to and from the accelerator as an array_view does; copy() packs the texels tightly, as AMP
// does. There is one accelerator, so a staging texture is a texture that remembers its associated accelerator_view.
// Not supported: a staging texture's data(), row_pitch and depth_pitch; Direct3D interop.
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

// IEEE binary16, for 16-bit float texels: rounded to nearest, ties to even
inline uint half_from_float(float f) {
  float_word w; w.f = f;
  const uint sign = (w.u >> 16) & 0x8000u;
  const uint exp = (w.u >> 23) & 0xffu;
  uint man = w.u & 0x7fffffu;
  if (exp == 0xffu) return sign | 0x7c00u | (man ? 0x200u : 0u);
  const int e = (int)exp - 127 + 15;
  if (e >= 31) return sign | 0x7c00u;
  if (e < -10) return sign;
  int shift = 13;
  uint h = 0;
  if (e <= 0) {  // a subnormal half
    man |= 0x800000u;
    shift = 14 - e;
  } else {
    h = (uint)e << 10;
  }
  h |= man >> shift;
  const uint rest = man & ((1u << shift) - 1u), mid = 1u << (shift - 1);
  if (rest > mid || (rest == mid && (h & 1u))) h++;  // may carry into the exponent, up to infinity
  return sign | h;
}
inline float half_to_float(uint h) {
  const uint sign = (h & 0x8000u) << 16;
  const uint exp = (h >> 10) & 0x1fu, man = h & 0x3ffu;
  float_word w;
  if (exp == 0) {
    w.f = (float)man * 5.9604644775390625e-8f;  // 2^-24
    w.u |= sign;
  } else {
    w.u = sign | (exp == 31u ? 0x7f800000u : (exp + 112u) << 23) | (man << 13);
  }
  return w.f;
}

// one scalar of `bits` bits, in the low bits of a word
template <class S> inline uint encode(S s, int bits) {
  const uint mask = bits >= 32 ? 0xffffffffu : (1u << bits) - 1u;
  if constexpr (kind_of<S>::k == kind_float) {
    if (bits == 16) return half_from_float(s);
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
    if (bits == 16) return half_to_float(u);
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

// level l of a mipmapped texture has each dimension halved l times, down to 1
template <int N> inline void next_level(extent<N> &e) {
  for (int d = 0; d < N; d++) e[d] = e[d] > 1 ? e[d] >> 1 : 1;
}

// what a texture and its views hold: the words of all the levels. `e` is a level's extent and `at` its first word.
template <class T, int N> struct storage {
  array_view<uint, 1> words;
  int bits;

  // from the level at `at` with extent e, `level` levels down: returns its first word and leaves its extent in e
  int seek(int at, extent<N> &e, int level) const {
    for (int l = 0; l < level; l++) {
      at += (int)e.size() * words_per_texel<T>(bits);
      next_level(e);
    }
    return at;
  }
  int linear(const index<N> &i, const extent<N> &e, int at) const {
    int o = 0;
    for (int d = 0; d < N; d++) o = o * e[d] + i[d];
    return at + o * words_per_texel<T>(bits);
  }
  T get(const index<N> &i, const extent<N> &e, int at) const { return load<T>(&words[index<1>(linear(i, e, at))], bits); }
  void set(const index<N> &i, const extent<N> &e, int at, const T &v) const {
    store<T>(&words[index<1>(linear(i, e, at))], bits, v);
  }

  // the channels, as floats, of the texel at position p: the border color outside a texture sampled with address_border
  void fetch(const int *p, const extent<N> &e, int at, const sampler &s, float *out) const {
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
    const T v = get(i, e, at);
    if constexpr (n == 1) out[0] = (float)v;
    else for (int k = 0; k < n; k++) out[k] = (float)v[k];
  }

  // one level filtered, as floats
  void sample_level(const sampler &s, const typename coordinates<N>::type &c, const extent<N> &e, int at, float *sum) const {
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
      fetch(p, e, at, s, v);
      for (int k = 0; k < n; k++) sum[k] += w * v[k];
    }
  }

  // At a level of detail counted from the level at `at`: clamped to the levels there are; filter_linear blends the two
  // levels around it, filter_point takes the nearest.
  T sample(const sampler &s, const typename coordinates<N>::type &c, const extent<N> &e, int at, int levels, float lod) const {
    typedef typename texel<T>::scalar S;
    static_assert(texel<T>::kind == kind_float || texel<T>::normalized, "sample needs a float, norm or unorm texture");
    const int n = texel<T>::size;
    const bool linear_filter = s.get_filter_mode() == filter_linear;
    const float top = (float)(levels - 1);
    float l = lod > 0.0f ? lod : 0.0f;
    if (l > top) l = top;
    if (!linear_filter) l = sycl::floor(l + 0.5f);
    const int level = (int)l;
    const float f = l - (float)level;
    extent<N> le = e;
    const int first = seek(at, le, level);
    float sum[4];
    sample_level(s, c, le, first, sum);
    if (f > 0.0f) {
      extent<N> ne = le;
      const int second = seek(first, ne, 1);
      float more[4];
      sample_level(s, c, ne, second, more);
      for (int k = 0; k < n; k++) sum[k] += f * (more[k] - sum[k]);
    }
    if constexpr (n == 1) return S(sum[0]);
    else if constexpr (n == 2) return T(S(sum[0]), S(sum[1]));
    else if constexpr (n == 3) return T(S(sum[0]), S(sum[1]), S(sum[2]));
    else return T(S(sum[0]), S(sum[1]), S(sum[2]), S(sum[3]));
  }

  // the four texels linear filtering would blend, one channel of each: at (x, y) offsets (0,1), (1,1), (1,0) and (0,0)
  typename short_vector<typename texel<T>::scalar, 4>::type gather(const sampler &s, const float_2 &c, const extent<N> &e,
                                                                   int at, int channel) const {
    static_assert(N == 2, "gather needs a texture of rank 2");
    static_assert(texel<T>::kind == kind_float || texel<T>::normalized, "gather needs a float, norm or unorm texture");
    typedef typename texel<T>::scalar S;
    const int row = (int)sycl::floor(c.y * (float)e[0] - 0.5f), col = (int)sycl::floor(c.x * (float)e[1] - 0.5f);
    float r[4];
    for (int k = 0; k < 4; k++) {
      const int p[2] = {row + (k < 2 ? 1 : 0), col + (k == 1 || k == 2 ? 1 : 0)};
      float v[4];
      for (int j = 0; j < 4; j++) v[j] = 0.0f;
      fetch(p, e, at, s, v);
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
                  : X::kind == kind_float ? b == 16 || b == 32
                  : X::normalized ? b == 8 || b == 16 : b == 8 || b == 16 || b == 32;
  if (!ok) throw runtime_exception("amp: this bits_per_scalar_element is not supported for the texel type");
  return b;
}

// how many mipmap levels a texture of extent e has when it is asked for `levels` of them; 0 asks for the whole chain
template <int N> inline unsigned check_levels(const extent<N> &e, unsigned levels) {
  int big = 1;
  for (int d = 0; d < N; d++)
    if (e[d] > big) big = e[d];
  unsigned full = 1;
  for (; big > 1; big >>= 1) full++;
  if (levels == 0) return full;
  if (levels > full) throw runtime_exception("amp: more mipmap_levels than the extent has");
  return levels;
}
template <class T, int N> inline size_t data_length(extent<N> e, unsigned levels, int bits) {
  size_t n = 0;
  for (unsigned l = 0; l < levels; l++, next_level(e)) n += (size_t)e.size() * (size_t)(texel<T>::size * bits / 8);
  return n;
}
struct access;
}  // namespace details

template <class T, int N = 1> class texture;
template <class T, int N = 1> class texture_view;
template <class T, int N = 1> class writeonly_texture_view;

// MSVC's read-only properties, for the front end that has them
#ifdef __NFCXX_CPPAMP__
#define NFCXX_AMP_PROPERTY(type, name) __declspec(property(get = get_##name)) type name;
#else
#define NFCXX_AMP_PROPERTY(type, name)
#endif

// element access by int, for the rank it goes with; `get` takes an index
#define NFCXX_AMP_TEXEL_ACCESS                                                                                     \
  T operator[](const index_t &i) const { return get(i); }                                                          \
  T operator()(const index_t &i) const { return get(i); }                                                          \
  template <int M = N, std::enable_if_t<M == 1, int> = 0> T operator[](int i) const { return get(index_t(i)); }    \
  template <int M = N, std::enable_if_t<M == 1, int> = 0> T operator()(int i) const { return get(index_t(i)); }    \
  template <int M = N, std::enable_if_t<M == 2, int> = 0> T operator()(int i0, int i1) const {                     \
    return get(index_t(i0, i1));                                                                                   \
  }                                                                                                                \
  template <int M = N, std::enable_if_t<M == 3, int> = 0> T operator()(int i0, int i1, int i2) const {             \
    return get(index_t(i0, i1, i2));                                                                               \
  }

template <class T, int N> class texture {
  typedef ::Concurrency::extent<N> extent_t;
  typedef ::Concurrency::index<N> index_t;
  typedef ::Concurrency::accelerator_view view_t;
  typedef details::texel<T> X;
  static view_t default_view() { return ::Concurrency::accelerator().get_default_view(); }

 public:
  static const int rank = N;
  typedef T value_type;
  typedef typename X::scalar scalar_type;

  extent_t extent;

  explicit texture(const extent_t &e, unsigned bits = 0, const view_t &av = default_view()) : texture(e, bits, 1u, av) {}
  texture(const extent_t &e, const view_t &av) : texture(e, 0u, 1u, av) {}
  // mipmap_levels 0: as many as the extent has
  texture(const extent_t &e, unsigned bits, unsigned mipmap_levels, const view_t &av = default_view())
      : extent(e), levels_(details::check_levels(e, mipmap_levels)), view_(av), associated_(av),
        data_{make_words(e, bits, levels_), details::check_bits<T>((int)bits)} { track(); }
  // staging textures: memory on av for use with the accelerator of `associated`
  texture(const extent_t &e, const view_t &av, const view_t &associated) : texture(e, 0u, av, associated) {}
  texture(const extent_t &e, unsigned bits, const view_t &av, const view_t &associated) : texture(e, bits, 1u, av) {
    associated_ = associated;
  }
  // from packed texel data, one level after another
  texture(const extent_t &e, const void *src, unsigned src_bytes, unsigned bits, const view_t &av = default_view())
      : texture(e, bits, 1u, av) { from_bytes(src, src_bytes); }
  texture(const extent_t &e, const void *src, unsigned src_bytes, unsigned bits, unsigned mipmap_levels,
          const view_t &av = default_view())
      : texture(e, bits, mipmap_levels, av) { from_bytes(src, src_bytes); }
  texture(const extent_t &e, const void *src, unsigned src_bytes, unsigned bits, const view_t &av, const view_t &associated)
      : texture(e, bits, av, associated) { from_bytes(src, src_bytes); }
  // from values
  template <class It, class = typename std::iterator_traits<It>::iterator_category>
  texture(const extent_t &e, It first, It last, unsigned bits = 0, const view_t &av = default_view())
      : texture(e, bits, 1u, av) { from_values(first, last); }
  template <class It, class = typename std::iterator_traits<It>::iterator_category>
  texture(const extent_t &e, It first, It last, const view_t &av) : texture(e, 0u, 1u, av) { from_values(first, last); }
  template <class It, class = typename std::iterator_traits<It>::iterator_category>
  texture(const extent_t &e, It first, It last, const view_t &av, const view_t &associated) : texture(e, 0u, av, associated) {
    from_values(first, last);
  }
  // all of the above with the extent as ints
  template <class... A, int M = N, std::enable_if_t<M == 1, int> = 0>
  explicit texture(int e0, A &&...a) : texture(extent_t(e0), static_cast<A &&>(a)...) {}
  template <class... A, int M = N, std::enable_if_t<M == 2, int> = 0>
  texture(int e0, int e1, A &&...a) : texture(extent_t(e0, e1), static_cast<A &&>(a)...) {}
  template <class... A, int M = N, std::enable_if_t<M == 3, int> = 0>
  texture(int e0, int e1, int e2, A &&...a) : texture(extent_t(e0, e1, e2), static_cast<A &&>(a)...) {}

  // a copy has its own data; a move takes the data along
  texture(const texture &o) : texture(o.extent, (unsigned)o.data_.bits, o.levels_, o.view_) {
    associated_ = o.associated_;
    ::Concurrency::copy(o.data_.words, data_.words);
  }
  texture(const texture &o, const view_t &av) : texture(o) { view_ = associated_ = av; }
  texture(const texture &o, const view_t &av, const view_t &associated) : texture(o) { view_ = av; associated_ = associated; }
  texture(texture &&o) : extent(o.extent), levels_(o.levels_), view_(o.view_), associated_(o.associated_), data_(o.data_) {
    track();
  }
  texture &operator=(const texture &o) {
    if (this != &o) *this = texture(o);
    return *this;
  }
  texture &operator=(texture &&o) {
    extent = o.extent;
    levels_ = o.levels_;
    view_ = o.view_;
    associated_ = o.associated_;
    data_ = o.data_;
    return *this;
  }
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
  unsigned get_mipmap_levels() const { return levels_; }
  // the bytes of all the levels
  unsigned get_data_length() const { return (unsigned)details::data_length<T>(extent, levels_, data_.bits); }
  extent_t get_mipmap_extent(unsigned level) const {
    extent_t e = extent;
    data_.seek(0, e, (int)level);
    return e;
  }
  extent_t get_mip_extent(unsigned level) const { return get_mipmap_extent(level); }
  view_t get_accelerator_view() const { return view_; }
  view_t get_associated_accelerator_view() const { return associated_; }
  NFCXX_AMP_PROPERTY(unsigned, bits_per_scalar_element)
  NFCXX_AMP_PROPERTY(unsigned, mipmap_levels)
  NFCXX_AMP_PROPERTY(unsigned, data_length)
  NFCXX_AMP_PROPERTY(view_t, accelerator_view)
  NFCXX_AMP_PROPERTY(view_t, associated_accelerator_view)

  // texels of the most detailed level; other levels are reached through a texture_view
  T get(const index_t &i) const { return data_.get(i, extent, 0); }
  NFCXX_AMP_TEXEL_ACCESS
  void set(const index_t &i, const T &v) { data_.set(i, extent, 0, v); }

  template <class D> void copy_to(D &&dest) const { copy(*this, static_cast<D &&>(dest)); }

  // packed texels of all the levels, host only
  void to_bytes(void *dst, unsigned bytes) const { copy(*this, dst, bytes); }
  void from_bytes(const void *src, unsigned bytes) { copy(src, bytes, *this); }

 private:
  friend struct details::access;
  template <class, int> friend class texture_view;
  unsigned levels_;
  view_t view_, associated_;
  details::storage<T, N> data_;

  static array_view<uint, 1> make_words(extent_t e, unsigned bits, unsigned levels) {
    const size_t per = (size_t)details::words_per_texel<T>(details::check_bits<T>((int)bits));
    size_t n = 0;
    for (unsigned l = 0; l < levels; l++, details::next_level(e)) n += (size_t)e.size() * per;
    array_view<uint, 1> w{::Concurrency::extent<1>((int)n)};
    return w;
  }
  template <class It> void from_values(It it, It last) {
    ::Concurrency::details::for_each_index(extent, [&](const index_t &i) {
      if (it != last) { data_.set(i, extent, 0, *it); ++it; }
    });
  }
  void track() {
#ifndef __NFCXX_SYCL_DEVICE__
    // as an array: a kernel cannot capture a texture by reference
    std::lock_guard<std::recursive_mutex> lock(::Concurrency::details::rt().mutex);
    ::Concurrency::details::rt().arrays.push_back({reinterpret_cast<const char *>(this), sizeof(*this)});
#endif
  }
};

// a view of one mipmap level of a texture; kernels capture it by value. set() is const, as in AMP.
template <class T, int N> class texture_view {
  typedef ::Concurrency::extent<N> extent_t;
  typedef ::Concurrency::index<N> index_t;

 public:
  static const int rank = N;
  typedef T value_type;
  typedef typename details::texel<T>::scalar scalar_type;
  extent_t extent;

  texture_view(texture<T, N> &t, unsigned mip_level = 0) : extent(t.extent), data_(t.data_) {
    if (mip_level >= t.levels_) throw runtime_exception("amp: the texture has no such mipmap level");
    at_ = data_.seek(0, extent, (int)mip_level);
  }
  extent_t get_extent() const { return extent; }
  unsigned get_bits_per_scalar_element() const { return (unsigned)data_.bits; }
  unsigned get_mipmap_levels() const { return 1; }
  unsigned get_data_length() const { return (unsigned)details::data_length<T>(extent, 1, data_.bits); }
  ::Concurrency::accelerator_view get_accelerator_view() const { return ::Concurrency::accelerator().get_default_view(); }
  NFCXX_AMP_PROPERTY(unsigned, bits_per_scalar_element)
  NFCXX_AMP_PROPERTY(unsigned, mipmap_levels)
  NFCXX_AMP_PROPERTY(unsigned, data_length)

  T get(const index_t &i) const { return data_.get(i, extent, at_); }
  NFCXX_AMP_TEXEL_ACCESS
  void set(const index_t &i, const T &v) const { data_.set(i, extent, at_, v); }
  void synchronize() const { data_.words.synchronize(); }
  template <class D> void copy_to(D &&dest) const { copy(*this, static_cast<D &&>(dest)); }

 private:
  friend struct details::access;
  template <class, int> friend class texture_view;
  details::storage<T, N> data_;
  int at_ = 0;
};

// a read-only view of a range of mipmap levels, which can be sampled
template <class T, int N> class texture_view<const T, N> {
  typedef ::Concurrency::extent<N> extent_t;
  typedef ::Concurrency::index<N> index_t;

 public:
  static const int rank = N;
  typedef const T value_type;
  typedef typename details::texel<T>::scalar scalar_type;
  extent_t extent;  // of the most detailed level in the view

  texture_view(const texture<T, N> &t) : extent(t.extent), data_(t.data_), levels_(t.levels_) {}
  texture_view(const texture<T, N> &t, unsigned most_detailed_mip, unsigned mip_levels = 1)
      : extent(t.extent), data_(t.data_) { narrow(0, t.levels_, most_detailed_mip, mip_levels); }
  texture_view(const texture_view<T, N> &v) : extent(v.extent), data_(v.data_), at_(v.at_) {}
  texture_view(const texture_view &v, unsigned most_detailed_mip, unsigned mip_levels) : extent(v.extent), data_(v.data_) {
    narrow(v.at_, v.levels_, most_detailed_mip, mip_levels);
  }
  extent_t get_extent() const { return extent; }
  unsigned get_bits_per_scalar_element() const { return (unsigned)data_.bits; }
  unsigned get_mipmap_levels() const { return levels_; }
  unsigned get_data_length() const { return (unsigned)details::data_length<T>(extent, levels_, data_.bits); }
  extent_t get_mipmap_extent(unsigned level) const {
    extent_t e = extent;
    data_.seek(0, e, (int)level);
    return e;
  }
  extent_t get_mip_extent(unsigned level) const { return get_mipmap_extent(level); }
  ::Concurrency::accelerator_view get_accelerator_view() const { return ::Concurrency::accelerator().get_default_view(); }
  NFCXX_AMP_PROPERTY(unsigned, bits_per_scalar_element)
  NFCXX_AMP_PROPERTY(unsigned, mipmap_levels)
  NFCXX_AMP_PROPERTY(unsigned, data_length)

  T get(const index_t &i) const { return data_.get(i, extent, at_); }
  // mip_level counts from the view's most detailed level
  T get(const index_t &i, unsigned mip_level) const {
    extent_t e = extent;
    const int at = data_.seek(at_, e, (int)mip_level);
    return data_.get(i, e, at);
  }
  NFCXX_AMP_TEXEL_ACCESS

  typedef typename details::coordinates<N>::type coordinates_type;
  T sample(const sampler &s, const coordinates_type &c, float level_of_detail = 0.0f) const {
    return data_.sample(s, c, extent, at_, (int)levels_, level_of_detail);
  }
  template <filter_mode Filter = filter_linear, address_mode Address = address_clamp>
  T sample(const coordinates_type &c, float level_of_detail = 0.0f) const {
    return sample(sampler(Filter, Address), c, level_of_detail);
  }
  // gather reads the most detailed level of the view
#define NFCXX_AMP_GATHER(name, channel)                                                                            \
  typename short_vector<scalar_type, 4>::type name(const sampler &s, const float_2 &c) const {                     \
    static_assert(channel < details::texel<T>::size, "the texture has no such channel");                           \
    return data_.gather(s, c, extent, at_, channel);                                                               \
  }                                                                                                                \
  template <address_mode Address = address_clamp>                                                                  \
  typename short_vector<scalar_type, 4>::type name(const float_2 &c) const {                                       \
    return name(sampler(filter_point, Address), c);                                                                \
  }
  NFCXX_AMP_GATHER(gather_red, 0)
  NFCXX_AMP_GATHER(gather_green, 1)
  NFCXX_AMP_GATHER(gather_blue, 2)
  NFCXX_AMP_GATHER(gather_alpha, 3)
#undef NFCXX_AMP_GATHER
  template <class D> void copy_to(D &&dest) const { copy(*this, static_cast<D &&>(dest)); }

 private:
  friend struct details::access;
  details::storage<T, N> data_;
  int at_ = 0;
  unsigned levels_ = 1;

  void narrow(int at, unsigned have, unsigned first, unsigned count) {
    if (count == 0 || first >= have || count > have - first)
      throw runtime_exception("amp: the texture has no such mipmap levels");
    at_ = data_.seek(at, extent, (int)first);
    levels_ = count;
  }
};
#undef NFCXX_AMP_TEXEL_ACCESS

template <class T, int N> class writeonly_texture_view {
 public:
  static const int rank = N;
  typedef T value_type;
  typedef typename details::texel<T>::scalar scalar_type;
  ::Concurrency::extent<N> extent;
  writeonly_texture_view(texture<T, N> &t) : extent(t.extent), view_(t) {}
  ::Concurrency::extent<N> get_extent() const { return extent; }
  unsigned get_bits_per_scalar_element() const { return view_.get_bits_per_scalar_element(); }
  unsigned get_data_length() const { return view_.get_data_length(); }
  ::Concurrency::accelerator_view get_accelerator_view() const { return view_.get_accelerator_view(); }
  NFCXX_AMP_PROPERTY(unsigned, bits_per_scalar_element)
  NFCXX_AMP_PROPERTY(unsigned, data_length)
  void set(const ::Concurrency::index<N> &i, const T &v) const { view_.set(i, v); }

 private:
  friend struct details::access;
  texture_view<T, N> view_;
};
#undef NFCXX_AMP_PROPERTY

// ------------------------------------------------------------------------------------------------ copy

namespace details {
// what copy() moves: `levels` levels from the one at word `at`, whose extent is e
template <class T, int N> struct region {
  const storage<T, N> &data;
  ::Concurrency::extent<N> e;
  int at;
  unsigned levels;
};

struct access {
  template <class T, int N> static region<T, N> of(const texture<T, N> &t) { return {t.data_, t.extent, 0, t.levels_}; }
  template <class T, int N> static region<T, N> of(const texture_view<T, N> &v) { return {v.data_, v.extent, v.at_, 1u}; }
  template <class T, int N> static region<T, N> of(const texture_view<const T, N> &v) {
    return {v.data_, v.extent, v.at_, v.levels_};
  }
  template <class T, int N> static region<T, N> of(const writeonly_texture_view<T, N> &v) { return of(v.view_); }
};

// the rank of what copy() reads from; 0 for anything else
template <class S> struct source_rank { static const int value = 0; };
template <class T, int N> struct source_rank<texture<T, N>> { static const int value = N; };
template <class T, int N> struct source_rank<texture_view<T, N>> { static const int value = N; };

// calls f(texel's first word) for the texels of a region in order: all its levels, or a box of its only one
template <class T, int N, class F> void for_each_texel(const region<T, N> &r, const F &f) {
  ::Concurrency::extent<N> e = r.e;
  int at = r.at;
  for (unsigned l = 0; l < r.levels; l++) {
    ::Concurrency::details::for_each_index(e, [&](const ::Concurrency::index<N> &i) { f(r.data.linear(i, e, at), i, e, at); });
    at = r.data.seek(at, e, 1);
  }
}
template <class T, int N, class F>
void for_each_texel(const region<T, N> &r, const ::Concurrency::index<N> &origin, const ::Concurrency::extent<N> &box,
                    const F &f) {
  if (r.levels != 1) throw runtime_exception("amp: a section of a mipmapped texture needs a view of one level");
  for (int d = 0; d < N; d++)
    if (origin[d] < 0 || box[d] < 0 || origin[d] + box[d] > r.e[d])
      throw runtime_exception("amp: a section outside the texture");
  ::Concurrency::details::for_each_index(box, [&](const ::Concurrency::index<N> &i) {
    const ::Concurrency::index<N> j = i + origin;
    f(r.data.linear(j, r.e, r.at), j, r.e, r.at);
  });
}

template <class T> inline size_t texel_bytes(int bits) { return (size_t)(texel<T>::size * bits / 8); }
template <class T> inline void read_texel(const array_view<uint, 1> &words, int first, int bits, char *&to) {
  uint w[8];
  for (int j = 0; j < words_per_texel<T>(bits); j++) w[j] = words[::Concurrency::index<1>(first + j)];
  std::memcpy(to, w, texel_bytes<T>(bits));
  to += texel_bytes<T>(bits);
}
template <class T> inline void write_texel(const array_view<uint, 1> &words, int first, int bits, const char *&from) {
  uint w[8] = {0};
  std::memcpy(w, from, texel_bytes<T>(bits));
  for (int j = 0; j < words_per_texel<T>(bits); j++) words[::Concurrency::index<1>(first + j)] = w[j];
  from += texel_bytes<T>(bits);
}

// whole region, or the box (origin, extent) of it
template <class T, int N, class... Box> void read_bytes(const region<T, N> &r, void *dst, unsigned bytes, const Box &...box) {
  size_t need = data_length<T>(r.e, r.levels, r.data.bits);
  if constexpr (sizeof...(Box) != 0) need = (size_t)(box, ...).size() * texel_bytes<T>(r.data.bits);
  if (bytes < need) throw runtime_exception("amp: the destination is smaller than the texture");
  char *to = static_cast<char *>(dst);
  for_each_texel(r, box..., [&](int first, const auto &, const auto &, int) { read_texel<T>(r.data.words, first, r.data.bits, to); });
}
template <class T, int N, class... Box>
void write_bytes(const region<T, N> &r, const void *src, unsigned bytes, const Box &...box) {
  size_t need = data_length<T>(r.e, r.levels, r.data.bits);
  if constexpr (sizeof...(Box) != 0) need = (size_t)(box, ...).size() * texel_bytes<T>(r.data.bits);
  if (bytes < need) throw runtime_exception("amp: the source is smaller than the texture");
  const char *from = static_cast<const char *>(src);
  for_each_texel(r, box..., [&](int first, const auto &, const auto &, int) { write_texel<T>(r.data.words, first, r.data.bits, from); });
}
template <class T, int N, class OutIt, class... Box> void read_values(const region<T, N> &r, OutIt dst, const Box &...box) {
  for_each_texel(r, box..., [&](int, const auto &i, const auto &e, int at) { *dst = r.data.get(i, e, at); ++dst; });
}
template <class T, int N, class InIt, class... Box>
void write_values(const region<T, N> &r, InIt first, InIt last, const Box &...box) {
  for_each_texel(r, box..., [&](int, const auto &i, const auto &e, int at) {
    if (first != last) { r.data.set(i, e, at, *first); ++first; }
  });
}
template <class T, int N> void copy_words(const region<T, N> &src, const region<T, N> &dst) {
  if (src.e != dst.e || src.levels != dst.levels || src.data.bits != dst.data.bits)
    throw runtime_exception("amp: copy between textures of different shapes");
  std::vector<uint> from;
  for_each_texel(src, [&](int first, const auto &, const auto &, int) { from.push_back((uint)first); });
  size_t k = 0;
  for_each_texel(dst, [&](int first, const auto &, const auto &, int) {
    for (int j = 0; j < words_per_texel<T>(dst.data.bits); j++)
      dst.data.words[::Concurrency::index<1>(first + j)] = src.data.words[::Concurrency::index<1>((int)from[k] + j)];
    k++;
  });
}
// through a buffer, so that the two boxes may be in the same texture
template <class T, int N>
void copy_box(const region<T, N> &src, const ::Concurrency::index<N> &src_origin, const region<T, N> &dst,
              const ::Concurrency::index<N> &dst_origin, const ::Concurrency::extent<N> &box) {
  if (src.data.bits != dst.data.bits) throw runtime_exception("amp: copy between textures of different formats");
  std::vector<char> buffer((size_t)box.size() * texel_bytes<T>(src.data.bits) + 1);
  read_bytes(src, buffer.data(), (unsigned)buffer.size(), src_origin, box);
  write_bytes(dst, buffer.data(), (unsigned)buffer.size(), dst_origin, box);
}
}  // namespace details

#define NFCXX_AMP_SOURCE(S) std::enable_if_t<details::source_rank<S>::value != 0, int> = 0
#define NFCXX_AMP_SOURCE_N(S) std::enable_if_t<details::source_rank<S>::value == N, int> = 0
#define NFCXX_AMP_ITERATOR(It) class = typename std::iterator_traits<It>::iterator_category

// from a texture, a texture_view or a view of const: all its levels, or a section of its only one
template <class S, NFCXX_AMP_SOURCE(S)> void copy(const S &src, void *dst, unsigned dst_bytes) {
  details::read_bytes(details::access::of(src), dst, dst_bytes);
}
template <class S, int N, NFCXX_AMP_SOURCE_N(S)>
void copy(const S &src, const ::Concurrency::index<N> &src_offset, const ::Concurrency::extent<N> &copy_extent, void *dst,
          unsigned dst_bytes) {
  details::read_bytes(details::access::of(src), dst, dst_bytes, src_offset, copy_extent);
}
template <class S, class OutIt, NFCXX_AMP_SOURCE(S), NFCXX_AMP_ITERATOR(OutIt)> void copy(const S &src, OutIt dst) {
  details::read_values(details::access::of(src), dst);
}
template <class S, int N, class OutIt, NFCXX_AMP_SOURCE_N(S), NFCXX_AMP_ITERATOR(OutIt)>
void copy(const S &src, const ::Concurrency::index<N> &src_offset, const ::Concurrency::extent<N> &copy_extent, OutIt dst) {
  details::read_values(details::access::of(src), dst, src_offset, copy_extent);
}

// to a texture or a writable view. One overload for each, so that they are preferred to std::copy, which the
// iterators of the standard containers bring in.
#define NFCXX_AMP_COPY_TO(DST)                                                                                      \
  template <class T, int N, std::enable_if_t<!std::is_const<T>::value, int> = 0>                                    \
  void copy(const void *src, unsigned src_bytes, DST dst) {                                                         \
    details::write_bytes(details::access::of(dst), src, src_bytes);                                                 \
  }                                                                                                                 \
  template <class T, int N, std::enable_if_t<!std::is_const<T>::value, int> = 0>                                    \
  void copy(const void *src, unsigned src_bytes, DST dst, const ::Concurrency::index<N> &dst_offset,                \
            const ::Concurrency::extent<N> &copy_extent) {                                                          \
    details::write_bytes(details::access::of(dst), src, src_bytes, dst_offset, copy_extent);                        \
  }                                                                                                                 \
  template <class InIt, class T, int N, std::enable_if_t<!std::is_const<T>::value, int> = 0, NFCXX_AMP_ITERATOR(InIt)> \
  void copy(InIt first, InIt last, DST dst) {                                                                       \
    details::write_values(details::access::of(dst), first, last);                                                   \
  }                                                                                                                 \
  template <class InIt, class T, int N, std::enable_if_t<!std::is_const<T>::value, int> = 0, NFCXX_AMP_ITERATOR(InIt)> \
  void copy(InIt first, InIt last, DST dst, const ::Concurrency::index<N> &dst_offset,                              \
            const ::Concurrency::extent<N> &copy_extent) {                                                          \
    details::write_values(details::access::of(dst), first, last, dst_offset, copy_extent);                          \
  }                                                                                                                 \
  template <class S, class T, int N, std::enable_if_t<!std::is_const<T>::value, int> = 0, NFCXX_AMP_SOURCE_N(S)>    \
  void copy(const S &src, DST dst) {                                                                                \
    details::copy_words(details::access::of(src), details::access::of(dst));                                        \
  }                                                                                                                 \
  template <class S, class T, int N, std::enable_if_t<!std::is_const<T>::value, int> = 0, NFCXX_AMP_SOURCE_N(S)>    \
  void copy(const S &src, const ::Concurrency::index<N> &src_offset, DST dst,                                       \
            const ::Concurrency::index<N> &dst_offset, const ::Concurrency::extent<N> &copy_extent) {               \
    details::copy_box(details::access::of(src), src_offset, details::access::of(dst), dst_offset, copy_extent);     \
  }
// (NFCXX_AMP_COMMA: a macro argument cannot hold a bare comma)
#define NFCXX_AMP_COMMA ,
NFCXX_AMP_COPY_TO(texture<T NFCXX_AMP_COMMA N> &)
NFCXX_AMP_COPY_TO(const texture_view<T NFCXX_AMP_COMMA N> &)
NFCXX_AMP_COPY_TO(const writeonly_texture_view<T NFCXX_AMP_COMMA N> &)
#undef NFCXX_AMP_COMMA
#undef NFCXX_AMP_COPY_TO
#undef NFCXX_AMP_SOURCE
#undef NFCXX_AMP_SOURCE_N
#undef NFCXX_AMP_ITERATOR

// every copy is done when it returns; amp.h's copy_async finds the overloads above
using ::Concurrency::copy_async;

}  // namespace graphics
}  // namespace Concurrency

#endif
