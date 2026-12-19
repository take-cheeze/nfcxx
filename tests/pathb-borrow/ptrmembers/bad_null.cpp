// The pointer member is null where the method reads through it: no pointee to check, so the call is refused (not accepted).
// EXIT: 3
// DIAG: refused:
// ALL: 3
struct Box { int *p; long n; int get() const { return *p; } };
int main() {
  Box b{nullptr, 1};
  return b.get();
}
