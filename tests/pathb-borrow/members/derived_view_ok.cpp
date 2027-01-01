// A member function of a base class that casts `this` down to the class derived from it. The base of a CRTP is an empty class
// (Getter<Impl>, as std::_Optional_base_impl<T, D> is, whose _M_get casts this to its _Optional_base<T>), or it has members of
// its own (Node and Leaf, as std::_Rb_tree_node_base and _Rb_tree_node<T>). The body reaches past the bytes of the type its
// parameter has, so it had no summary (`local access is outside its storage range`). Its summary now names the class it casts to,
// (read (struct "Impl")), and a caller that has an Impl there is checked as for a function that takes an Impl.
// EXIT: 0
// ALL: 0
template <class D> struct Getter {
  int get() const { return static_cast<const D *>(this)->v; }
  int &ref() { return static_cast<D *>(this)->v; }
};
struct Impl : Getter<Impl> {
  int v;
};
struct Node {
  Node *next;
  int key() const;
};
struct Leaf : Node {
  int k;
};
int Node::key() const { return static_cast<const Leaf *>(this)->k; }
int through(Impl &i) { return i.get(); }
int main() {
  Impl i;
  i.v = 3;
  i.ref() += 1;
  Leaf l;
  l.next = 0;
  l.k = 5;
  Node &n = l;
  return i.get() + through(i) + l.key() + n.key() - 18;
}
