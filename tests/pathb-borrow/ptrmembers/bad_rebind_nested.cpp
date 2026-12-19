// The method reads through the member, then calls a function that may rebind it: at its return the member is not the one
// the summary reached, so the method has no summary.
// EXIT: 3
// DIAG: refused:
// ALL: 3
struct N { int v; };
struct H {
  N *head;
  void reset() { head = nullptr; }
  int g3() { int v = head->v; reset(); return v; }
};
int main() {
  N n{1};
  H h{&n};
  return h.g3();
}
