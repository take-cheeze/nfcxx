// The same for a method that writes through the member.
// EXIT: 1
// DIAG: use-after-scope: x
// ALL: 1
struct Box { int *p; long n; void set(int v) { *p = v; } };
int main() {
  Box b{nullptr, 1};
  {
    int x = 1;
    b = Box{&x, 1};
  }
  b.set(2);
  return 0;
}
