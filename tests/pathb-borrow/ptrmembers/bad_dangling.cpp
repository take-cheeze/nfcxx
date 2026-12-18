// The object outlives the local its pointer member points to, and the method then reads through the member.
// EXIT: 1
// DIAG: use-after-scope: x
// ALL: 1
struct Box { int *p; long n; int get() const { return *p; } };
int main() {
  Box b{nullptr, 1};
  {
    int x = 1;
    b = Box{&x, 1};
  }
  return b.get();
}
