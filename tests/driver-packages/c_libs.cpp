// dynamic_cast, operator new and exceptions of the library's types: all from libstdc++, or its unwinder meets EDG's std::type_info.
#include <stdexcept>
#include <typeinfo>
extern "C" int part(int);
struct A { virtual ~A() {} };
struct B : A { int x = 5; };
__attribute__((noinline)) int f(A *a) { B *b = dynamic_cast<B *>(a); return b ? b->x : -1; }
int main() {
  B b;
  A a;
  int *p = new int(f(&b)), caught = 0;
  try { throw std::bad_cast(); } catch (const std::exception &) { caught++; }
  try { throw nullptr; } catch (void *) { caught++; }
  int bad = *p != 5 || f(&a) != -1 || caught != 2 || part(1) != 2;
  delete p;
  return bad;
}
