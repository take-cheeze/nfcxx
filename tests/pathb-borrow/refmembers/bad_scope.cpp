// The struct (and the local its member refers to) die before the method reads through the member.
// EXIT: 1
// DIAG: use-after-scope: w
// ALL: 1
struct Ref { int &r; int get() const { return r; } };
int main() {
  Ref *p;
  {
    int n = 1;
    Ref w = {n};
    p = &w;
  }
  return p->get();
}
