// EXIT: 3
// DIAG: refused: calls require lifetime/effect contracts
// A closure over the this of a heap object, made by a member function and returned: the function that returns it has no contract, so the delete below is never reached by a use.
struct A {
  int v = 7;
  auto mk() { return [this] { return v; }; }
};
int main() {
  A* p = new A;
  auto f = p->mk();
  delete p;
  return f();
}
