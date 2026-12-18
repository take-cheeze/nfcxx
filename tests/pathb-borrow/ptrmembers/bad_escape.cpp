// The method stores the member's pointer into another argument: the pointee would be reachable after the call.
// EXIT: 3
// DIAG: refused:
// ALL: 3
struct Box { int *p; long n; void stash(int **out) { *out = p; } };
int main() {
  int x = 1;
  Box b{&x, 1};
  int *o = nullptr;
  b.stash(&o);
  return *o;
}
