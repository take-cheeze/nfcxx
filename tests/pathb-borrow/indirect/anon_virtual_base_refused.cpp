// EXIT: 3
// DIAG: contracted calls require direct function symbols
// A closed class with a virtual base: its vtable has a vbase-offset word before the slots, so the entry is not at 16+8*slot.
namespace {
struct V { int v = 0; };
struct S : virtual V {
  virtual int *g(int *p) { return p; }
  virtual ~S() {}
};
}  // namespace
int *call(S *s) { int local = 1; return s->g(&local); }
[[nfcxx::unchecked]] int main() { S s; return *call(&s); }
