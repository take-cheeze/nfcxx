// The method stores its argument's address into the object the member points to: the pointee would hold it after the call.
// EXIT: 3
// DIAG: refused:
// ALL: 3
struct N { int v; N *next; };
struct L { N *head; void link(N *o) { head->next = o; } };
int main() {
  N n{1, nullptr};
  L l{&n};
  {
    N m{2, nullptr};
    l.link(&m);
  }
  return n.next->v;
}
