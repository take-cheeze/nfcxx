// PATHB-ONLY: a pointer to a function does not convert to void * by itself (a warning with the other front end)
// EXPECT: 0
// g++ and clang refuse it, so traits ask for it: range-v3's is_object, std::is_convertible.
#include <type_traits>
static_assert(!std::is_convertible<void (*)(), void *>::value, "");
static_assert(!std::is_convertible<void (*)(), const volatile void *>::value, "");
static_assert(std::is_convertible<int *, const volatile void *>::value, "");
void take(const volatile void *);
template <class T> constexpr bool object(long) { return false; }
template <class T> constexpr bool object(int, decltype(take(static_cast<T *>(nullptr))) * = nullptr) { return true; }
static_assert(object<int>(0) && object<int[2]>(0) && !object<int(int)>(0), "");
static int f(const void *) { return 1; }
static int f(...) { return 2; }
static void g() {}
int main() {
  void *p = (void *)g, *q = reinterpret_cast<void *>(&g);   // a cast does
  return p == q && f(g) == 2 && f(p) == 1 && f(nullptr) == 1 ? 0 : 1;
}
