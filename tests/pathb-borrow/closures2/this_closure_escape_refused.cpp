// EXIT: 3
// DIAG: refused: calls require lifetime/effect contracts
// A closure over a local object returned by value out of the frame that owns the object.
struct C {
  int v = 1;
  auto make() { return [this]() { return v; }; }
};
static auto leak() {
  C c;
  auto f = c.make();
  return f;
}
int main() {
  auto f = leak();
  return f();
}
