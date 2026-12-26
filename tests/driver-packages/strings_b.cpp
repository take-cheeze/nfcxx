#if __has_include(<meta>) && __GNUC__ >= 16
#include <meta>
template <const char *P> struct A { static const char *f() { return P; } };
constexpr const char *p = std::define_static_string("xyzw");
const char *(*other)() = &A<p>::f;
#endif
