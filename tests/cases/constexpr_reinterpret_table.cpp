// EXPECT: 0
// The address of a const table that holds reinterpret_cast values is a constant (GCC and Clang accept it); only a read of
// its value in a constant expression is not. dn2cpp's metadata tables (constexpr handles of const rows of function
// addresses cast to void*) are written this way, with C-style casts (void*)&f, which act as a reinterpret_cast.
struct Row { void* fn; int n; };
struct Handle { const Row* p; constexpr Handle(const Row* r) : p(r) {} };
static int f() { return 5; }
static const Row rows[] = { { reinterpret_cast<void*>(&f), 2 }, { nullptr, 3 } };
static constexpr Handle h{ rows };
static constexpr Handle h1{ rows + 1 };
static int g() { return 7; }
static const Row crows[] = { { (void*)&g, 1 } };
static constexpr Handle ch{ crows };
static const Row one = { (void*)&f, 4 };
static constexpr Handle oh{ &one };
int main() {
  if (h.p != rows || h1.p != &rows[1] || ch.p != crows || oh.p != &one) return 1;
  if (((int (*)())ch.p->fn)() != 7 || ((int (*)())oh.p->fn)() + oh.p->n != 9) return 2;
  int (*fp)() = reinterpret_cast<int (*)()>(h.p->fn);
  return fp() + h.p->n + h1.p->n - 10;
}
