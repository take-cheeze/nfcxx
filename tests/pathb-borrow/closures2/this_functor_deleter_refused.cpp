// EXIT: 3
// DIAG: refused:
// A std::function made of a program functor whose call operator deletes the object: the functor's operator() joins the call graph.
#include <cstdio>
#include <functional>
struct A;
struct Killer {
  A* p;
  void operator()() const;
};
struct A {
  int v = 7;
  int go() {
    auto f = [this] { return v; };
    std::function<void()> g = Killer{this};
    g();
    return f();
  }
};
void Killer::operator()() const { delete p; }
int main() {
  A* a = new A;
  printf("%d\n", a->go());
}
