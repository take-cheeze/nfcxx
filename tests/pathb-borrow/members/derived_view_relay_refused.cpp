// A function that has only the base itself and passes it to one that casts down (derived_view_ok.cpp): its own argument is the
// Node's bytes, where the callee asks for a Leaf. It has no summary, so its caller is refused though the object it passes is a Leaf.
// EXIT: 3
// DIAG: refused: calls require lifetime/effect contracts
// ALL: 3
struct Node {
  Node *next;
  int key() const;
};
struct Leaf : Node {
  int k;
};
int Node::key() const { return static_cast<const Leaf *>(this)->k; }
int relay(const Node &n) { return n.key(); }
int main() {
  Leaf l;
  l.next = 0;
  l.k = 2;
  return relay(l);
}
