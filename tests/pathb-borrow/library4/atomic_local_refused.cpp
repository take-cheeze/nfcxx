// EXIT: 3
// DIAG: refused: external-only call argument may name local storage
// The atomic builtins take external memory only: an atomic that is a local of the frame is refused (no contract describes its bytes).
static int f() {
  int local = 0;
  return (int)__atomic_fetch_add(&local, 1, __ATOMIC_SEQ_CST) + local;
}
int main() { return f(); }
