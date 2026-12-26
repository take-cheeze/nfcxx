// A cast of a function to a reference to it is that function: its value is its address (Catch2's GENERATE of functions)
#include <cstdio>
#include <cstring>
#include <type_traits>
#include <utility>
typedef int Fn(int);
typedef int (*F)(int);
struct S { F f; S(F &&g) : f(static_cast<F &&>(g)) {} };
#define NO __attribute__((noinline))
NO int one(int x) { return x + 1; }
NO int two(int x) { return x + 2; }
NO F init(Fn &x) { F t(static_cast<Fn &&>(x)); return t; }
NO F ret(Fn &x) { return static_cast<Fn &&>(x); }
NO F lvalue(Fn &x) { return static_cast<Fn &>(x); }
NO F old(Fn &x) { return (Fn &&)x; }
NO F same(Fn &x) { return reinterpret_cast<Fn &>(x); }
NO F address(Fn &x) { return &static_cast<Fn &&>(x); }
NO int call(Fn &x) { return static_cast<Fn &&>(x)(10); }
NO F pick(bool c, Fn &x, Fn &y) { return c ? static_cast<Fn &&>(x) : static_cast<Fn &&>(y); }
NO F bound(Fn &x) { Fn &&r = static_cast<Fn &&>(x); return r; }
NO F direct() { return static_cast<Fn &&>(two); }
template <class T, class U> NO T conv(U &&u) { return T(static_cast<std::remove_reference_t<U> &&>(u)); }
template <class... A> NO int all(A &&...a) { int n = 0; for (S s : {S(static_cast<std::remove_reference_t<A> &&>(a))...}) n = n * 100 + s.f(10); return n; }
// this one does read: the bytes at the pointer that is taken for a function
NO F read(Fn &x) { return reinterpret_cast<F &>(x); }
int main() {
  F p = two, q;
  std::memcpy(&q, (void *)&p, sizeof q);
  printf("%d %d %d %d %d %d %d %d %d %d %d %d %d %d\n", init(one) == one, ret(one)(1), lvalue(two)(1), old(two) == two, same(one) == one, address(two) == two,
         call(two), pick(true, one, two)(5), pick(false, one, two)(5), bound(one)(7), direct()(8), conv<F>(two)(9), all(one, two, one),
         read(reinterpret_cast<Fn &>(p)) == q);
}
