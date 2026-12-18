// Only one level is followed: a pointer loaded from the pointee has no known provenance, so the method has no summary.
// EXIT: 3
// DIAG: refused:
// ALL: 3
struct N { int v; N *next; };
struct H {
  N *head;
  int second() const { return head->next->v; }
};
int main() {
  N b{2, nullptr};
  N a{1, &b};
  H h{&a};
  return h.second();
}
