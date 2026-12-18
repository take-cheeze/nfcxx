// A method reads through a plain pointer member: its summary is (held 0 0 read), and the caller checks the pointee where it
// calls: a local (live, initialized), memory reached through a pointer parameter, a pointer member of a struct pointee is not followed.
// EXIT: 0
// DIAG: ok: local lifetime checks passed
// ALL: 0
struct Box {
  int *p;
  long n;
  int get() const { return *p; }
};
int use_local() {
  int x = 5;
  Box b{&x, 1};
  return b.get();
}
int use_ext(Box *b) { return b->get(); }
int main() { return use_local() + use_ext(nullptr); }
