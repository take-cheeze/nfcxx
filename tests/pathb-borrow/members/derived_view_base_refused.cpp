// The cast down is not trusted: the summary asks the caller for the derived class (derived_view_ok.cpp), and a caller whose
// object is the base alone has no such bytes. It is refused, not accepted: Node::key reads past the Node.
// EXIT: 3
// DIAG: refused: local access is outside its storage range
// ALL: 3
struct Node {
  Node *next;
  int key() const;
};
struct Leaf : Node {
  int k;
  int pad;
};
int Node::key() const { return static_cast<const Leaf *>(this)->k; }
int of(const Leaf &l) { return l.key(); }
int main() {
  Node n;
  n.next = 0;
  return n.key();
}
