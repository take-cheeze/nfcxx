// nfcast-rb's static build (NFCAST_RB_STATIC_CALLS): a host without dynamic symbols, or whose calls through a pointer must
// have the callee's exact signature (a wasm host), gives the interpreter a table of the runtime's functions and objects by
// name. Each function comes with a thunk that takes the interpreter's words and calls it with its own parameter types.
// The host defines static_symbol, usually with gen_static_table.rb's table of a header's functions:
//
//   #include "mrbrt.h"
//   #include "nfcast_rb_static.hpp"
//   static const nfcast_rb::StaticSym kSyms[] = {
//   #include "nfcast_rb_static_table.inc"   // NFCAST_RB_STATIC_FN(name) and NFCAST_RB_STATIC_OBJ(name) lines
//   };
//   NFCAST_RB_STATIC_LOOKUP(kSyms)
#ifndef NFCAST_RB_STATIC_HPP
#define NFCAST_RB_STATIC_HPP

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <type_traits>
#include <utility>
#include <vector>

namespace nfcast_rb {

struct StaticSym {
  const char* name;
  void* addr;
  std::uint64_t (*call)(const std::uint64_t*);  // null for an object
};

// the entry of name, or null (the host's)
const StaticSym* static_symbol(const char* name);

// a word as a parameter of type T, and a result as a word: pointers and integers by value, doubles by their bits
template <class T>
inline T static_arg(std::uint64_t w) {
  if constexpr (std::is_pointer_v<T>) {
    return reinterpret_cast<T>(static_cast<std::uintptr_t>(w));
  } else if constexpr (std::is_same_v<T, double>) {
    double d;
    std::memcpy(&d, &w, sizeof d);
    return d;
  } else if constexpr (std::is_same_v<T, float>) {
    double d;
    std::memcpy(&d, &w, sizeof d);
    return static_cast<float>(d);
  } else {
    static_assert(std::is_integral_v<T> || std::is_enum_v<T>, "a parameter the static thunks do not pass");
    return static_cast<T>(w);
  }
}
template <class T>
inline std::uint64_t static_ret(T v) {
  if constexpr (std::is_pointer_v<T>) {
    return static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(v));
  } else if constexpr (std::is_floating_point_v<T>) {
    double d = v;
    std::uint64_t w;
    std::memcpy(&w, &d, sizeof w);
    return w;
  } else {
    return static_cast<std::uint64_t>(v);
  }
}

template <auto F>
struct StaticThunk;
template <class R, class... A, R (*F)(A...)>
struct StaticThunk<F> {
  template <std::size_t... I>
  static std::uint64_t invoke(const std::uint64_t* a, std::index_sequence<I...>) {
    if constexpr (std::is_void_v<R>) {
      F(static_arg<A>(a[I])...);
      return 0;
    } else {
      return static_ret<R>(F(static_arg<A>(a[I])...));
    }
  }
  static std::uint64_t call(const std::uint64_t* a) { return invoke(a, std::index_sequence_for<A...>{}); }
};

}  // namespace nfcast_rb

// the names as linked: a header macro may rename a function (mrbrt.h's mrbbc_main_object under MRBBC_SOURCE_POSITIONS)
#define NFCAST_RB_STATIC_NAME(n) NFCAST_RB_STATIC_NAME_(n)
#define NFCAST_RB_STATIC_NAME_(n) #n
#define NFCAST_RB_STATIC_FN(n) {NFCAST_RB_STATIC_NAME(n), reinterpret_cast<void*>(&n), &::nfcast_rb::StaticThunk<&n>::call},
#define NFCAST_RB_STATIC_OBJ(n) {NFCAST_RB_STATIC_NAME(n), reinterpret_cast<void*>(&n), nullptr},
// static_symbol over the table sorted by those names once (a rename can move an entry from where the header's name sorts)
#define NFCAST_RB_STATIC_LOOKUP(table)                                                                          \
  const ::nfcast_rb::StaticSym* ::nfcast_rb::static_symbol(const char* name) {                                   \
    constexpr std::size_t n = sizeof(table) / sizeof(table[0]);                                                  \
    static const std::vector<const ::nfcast_rb::StaticSym*> sorted = [] {                                        \
      std::vector<const ::nfcast_rb::StaticSym*> v;                                                              \
      for (const auto& e : table) v.push_back(&e);                                                               \
      std::sort(v.begin(), v.end(), [](auto* x, auto* y) { return std::strcmp(x->name, y->name) < 0; });       \
      return v;                                                                                                  \
    }();                                                                                                         \
    std::size_t lo = 0, hi = n;                                                                                  \
    while (lo < hi) {                                                                                            \
      std::size_t mid = (lo + hi) / 2;                                                                           \
      int c = std::strcmp(sorted[mid]->name, name);                                                              \
      if (c == 0) return sorted[mid];                                                                            \
      if (c < 0) lo = mid + 1;                                                                                   \
      else hi = mid;                                                                                             \
    }                                                                                                            \
    return nullptr;                                                                                              \
  }

#endif
