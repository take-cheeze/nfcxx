// A method that writes its own object and reads through a pointer member keeps the member: the summary has the object `write` and the
// member held, whose body is checked not to rebind it, so a second call through the same member is checked too.
// EXIT: 0
// DIAG: ok: local lifetime checks passed
// ALL: 0
struct Box {
  int *p;
  long n;
  int next() { int r = *p; n++; return r; }
};
int main() {
  int x = 1;
  Box b{&x, 1};
  return b.next() + b.next();
}
