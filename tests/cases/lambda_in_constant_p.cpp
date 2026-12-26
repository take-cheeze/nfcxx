// EXPECT: 0
// NFCXX-FLAGS: -std=c++17
// A lambda in the operand of __builtin_constant_p before C++20, which GCC does not call unevaluated: Catch2's CHECK has it so
template <class F> int run(F f) { return f(); }
static int count;
#define CHECK(...) ((void)__builtin_constant_p(__VA_ARGS__), count += (__VA_ARGS__) ? 0 : 1)
template <class T> void t(T k) { CHECK(run([k]() { return k * 2; }) == 6); }
int main() {
  int n = 4;
  CHECK(run([&]() { return ++n; }) == 5);   // (the operand is not run)
  CHECK(n == 5);
  t(3);
  t(3L);
  return count + (__builtin_constant_p([] { return 1; }()) ? 0 : 0);
}
