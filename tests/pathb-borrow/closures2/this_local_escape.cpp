// EXIT: 1
// DIAG: return-local-address: x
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
