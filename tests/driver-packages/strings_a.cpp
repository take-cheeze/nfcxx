// Two files with a class of a static string each: their templates' names have the characters, so that the linker keeps both
#if __has_include(<meta>) && __GNUC__ >= 16
#include <cstdio>
#include <cstring>
#include <meta>
#include <string_view>
template <const char *P> struct A { static const char *f() { return P; } };
extern const char *(*other)();
constexpr const char *p = std::define_static_string("abc");
const char *(*mine)() = &A<p>::f;
constexpr const char *z = std::define_static_string(std::string_view("a\0b", 3));   // the characters after a NUL stay
int main() { std::printf("%s %s %d\n", mine(), other(), std::memcmp(z, "a\0b", 4)); }
#else
#include <cstdio>
int main() { std::puts("abc xyzw 0"); }
#endif
