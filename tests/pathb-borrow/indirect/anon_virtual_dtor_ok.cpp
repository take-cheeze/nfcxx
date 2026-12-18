// EXIT: 0
// A virtual destructor is a virtual call too (the complete-object and deleting destructors are slots of the table).
namespace {
struct Base {
  int v = 1;
  virtual int get() { return v; }
  virtual ~Base() {}
};
struct Derived : Base {
  int get() override { return v + 1; }
};
}  // namespace
int run(bool two) {
  Base *p = two ? static_cast<Base *>(new Derived) : new Base;
  int r = p->get();
  delete p;
  return r;
}
int main() { return run(true) == 2 ? 0 : 1; }
