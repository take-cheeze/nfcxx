// The member is overwritten by an aggregate copy of the whole object.
// EXIT: 3
// DIAG: refused:
// ALL: 3
struct Box {
  int *p;
  long n;
  int reset(const Box &z) { int v = *p; *this = z; return v; }
};
int main() {
  int x = 1, y = 2;
  Box b{&x, 1}, z{&y, 2};
  return b.reset(z);
}
