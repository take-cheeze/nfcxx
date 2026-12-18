// EXIT: 0
// DIAG: ok: local lifetime checks passed
// [&] and [=] in a member function capture this implicitly (the body names a member): same reference member.
#include <functional>
struct C {
  int v = 1, k = 2;
  int a() { std::function<int()> f = [&] { return v + k; }; v = 3; return f(); }
  int b() { auto g = [=] { return v * k; }; return g(); }
  void c() { auto g = [&] { v++; k++; }; g(); g(); }
};
int main() {
  C c;
  c.c();
  return c.a() + c.b();
}
