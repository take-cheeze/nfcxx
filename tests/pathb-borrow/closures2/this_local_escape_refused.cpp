// EXIT: 3
// DIAG: refused: calls require lifetime/effect contracts
// A closure over this and a local of the member function returned by value: the local ends with the call.
struct C {
  int v = 1;
  auto bad() {
    int x = 4;
    return [this, &x]() { return v + x; };
  }
};
int main() {
  C c;
  auto f = c.bad();
  return f();
}
