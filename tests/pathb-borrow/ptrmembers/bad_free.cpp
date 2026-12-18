// The method frees what the member points to: the caller's object would hold a dangling pointer after the call.
// EXIT: 3
// DIAG: refused:
// ALL: 3
struct Box {
  int *p;
  long n;
  int take() { int v = *p; delete p; return v; }
};
int main() {
  Box b{new int(1), 1};
  return b.take();
}
