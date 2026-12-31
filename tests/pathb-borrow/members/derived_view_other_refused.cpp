// The base inside an object of another class (derived_view_base_refused.cpp): Other is as large as a Leaf, but no Leaf lies at its
// Node, so the Leaf that Node::key asks for is not a declared subobject of it. Refused.
// EXIT: 3
// DIAG: refused: semantic aggregate borrow does not match a declared subobject
// ALL: 3
struct Node {
  Node *next;
  int key() const;
};
struct Leaf : Node {
  int k;
};
struct Other : Node {
  float f;
};
int Node::key() const { return static_cast<const Leaf *>(this)->k; }
int of(const Leaf &l) { return l.key(); }
int main() {
  Other o;
  o.next = 0;
  o.f = 1.0f;
  return o.key();
}
