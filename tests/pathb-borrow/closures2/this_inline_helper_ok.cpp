// EXIT: 0
// DIAG: ok: local lifetime checks passed
// An inline function and a function template are COMDAT (weak, not weak attr): their bodies are the definition, and are analysed.
#include <cstdio>
inline int twice(int x) { return x + x; }
template <class T> T add(T a, T b) { return a + b; }
struct A {
  int v = 7;
  int go() {
    auto f = [this]() { return v; };
    return f() + twice(2) + add(1, 2);
  }
};
int main() {
  A a;
  printf("%d\n", a.go());
}
