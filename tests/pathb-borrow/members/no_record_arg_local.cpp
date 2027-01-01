// The summary of an argument without a record says external memory: a caller cannot pass a local's address under that type.
// EXIT: 3
// DIAG: external-only call argument may name local storage
// ALL: 3
struct Impl;
bool live(const Impl *p) { return p != 0; }
int main() {
  long cell = 0;
  return live(reinterpret_cast<const Impl *>(&cell)) ? 0 : 1;
}
