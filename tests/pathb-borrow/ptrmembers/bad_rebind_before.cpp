// The method rebinds the member (through a call) and then reads through it: what it reads is not what the caller checked.
// EXIT: 3
// DIAG: refused:
// ALL: 3
struct N { int v; };
struct H {
  N *head;
  void reset() { head = nullptr; }
  int g2() { reset(); return head->v; }
};
int main() {
  N n{1};
  H h{&n};
  return h.g2();
}
