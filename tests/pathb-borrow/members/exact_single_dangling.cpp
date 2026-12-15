// The moved-to object's pointer to the inner node outlives the node: the exact into effect carries the node's loan
// into it, and the read after the block is reported.
// EXIT: 1
// ALL: 1
// DIAG: use-after-scope: x
struct Node { int v; };
struct Ref {
  Node *n;
  Ref() = default;
  Ref(Ref &&o) : n(o.n) { o.n = nullptr; }
};
int main() {
  Node *p;
  {
    Node x{1};
    Ref a;
    a.n = &x;
    Ref b(static_cast<Ref &&>(a));
    p = b.n;
  }
  return p->v;
}
