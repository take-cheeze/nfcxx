// The pointee is a struct, read and written field by field through the member. The member of the pointee that is itself a pointer
// is not followed (see bad_chain.cpp); two members of one object that point to distinct locals do not overlap.
// EXIT: 0
// DIAG: ok: local lifetime checks passed
// ALL: 0
struct N { int v; N *next; };
struct H {
  N *head;
  int cnt;
  int first() const { return head->v; }
  void bump() const { head->v += cnt; }
};
int main() {
  N n{1, nullptr}, m{2, nullptr};
  H h{&n, 2}, g{&m, 3};
  h.bump();
  g.bump();
  return h.first() + g.first() + n.v + m.v;
}
