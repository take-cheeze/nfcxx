// NFCXX-FLAGS: -std=c++26 -freflection
// EXPECT: 3
// A consteval call (parameters_of) as the argument of another (define_static_array) in the range of a `template for` in a
// function template, then a class prvalue (a lambda's result) placed by new in another: EDG left the first call's failure to
// fold on its own pending for an enclosing constructor, and the elided copy constructor of the second reported it ("call to
// consteval function parameters_of did not produce a valid constant expression"). nfcasbind's generic calls
// (lib/asbind, gen_result) met it; docs/notes/reflection.md, "EDG gaps" 5.
#include <meta>
#include <new>
#include <type_traits>
struct V { float x = 1, y = 2; };
V make() { return V(); }
template <std::meta::info F> int count_params()
{
  int n = 0;
  template for (constexpr std::meta::info p : std::define_static_array(std::meta::parameters_of(F))) n += sizeof(p) > 0;
  return n;
}
template <class R, class Call> void put(void *mem, Call &&f) { new (mem) std::remove_cv_t<R>(f()); }
void two(int, int) {}
int main()
{
  int n = count_params<^^two>();
  alignas(V) unsigned char buf[sizeof(V)];
  put<V>(buf, [&]() -> V { return make(); });
  return n + (int)((V *)buf)->x;   // 3
}
