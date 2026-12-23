// EXPECT: 42
// Functions that differ only in what their pointers point to are one in the object (scripts/pathb-ir-flat.rb, --merge-functions).
// What a program can tell of them must stay: the results, static variables, addresses, type identity and which catch takes what.
#include <typeinfo>
#include <vector>

struct A { int a, b; };
struct B { int a, b; };
struct C { int a, b, c; };

template <class T> __attribute__((noinline)) int second(T* p) { return p->b; }
template <class T> __attribute__((noinline)) int through(T* p) { return second(p) + 1; }
template <class T> __attribute__((noinline)) int count(T* p) { static int n = 0; n += p != nullptr; return n; }
template <class T> __attribute__((noinline)) T* next(T* p) { return p + 1; }
template <class T> __attribute__((noinline)) const std::type_info& type(T*) { return typeid(T); }
template <class T> __attribute__((noinline)) void raise(T* p) { throw p; }
template <class T> __attribute__((noinline)) bool takes(void (*f)(A*), A* p) {
  try { f(p); } catch (T*) { return true; } catch (...) { return false; }
  return false;
}

static int check() {
  A a[2] = {{1, 2}, {3, 4}};
  B b[2] = {{5, 6}, {7, 8}};
  C c[2] = {{1, 2, 3}, {4, 5, 6}};
  if (through(a) != 3 || through(b) != 7 || through(c) != 3) return 1;
  if (count(a) != 1 || count(a) != 2 || count(b) != 1) return 2;
  if (next(a)->a != 3 || next(b)->a != 7 || next(c)->a != 4) return 3;
  if (type(a) != typeid(A) || type(b) != typeid(B)) return 4;
  int (*volatile fa)(A*) = second<A>;
  int (*volatile fb)(B*) = second<B>;
  if (reinterpret_cast<void*>(fa) == reinterpret_cast<void*>(fb)) return 5;
  if (fa(a) != 2 || fb(b) != 6) return 6;
  if (!takes<A>(raise<A>, a) || takes<B>(raise<A>, a)) return 7;
  std::vector<A*> va;
  std::vector<B*> vb;
  for (int i = 0; i < 100; i++) { va.push_back(a + i % 2); vb.push_back(b + i % 2); }
  int sum = 0;
  for (int i = 0; i < 100; i++) sum += va[i]->a + vb[i]->b;
  return sum == 50 * (1 + 3 + 6 + 8) ? 42 : 8;
}

int main() { return check(); }
