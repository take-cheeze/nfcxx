// A move constructor takes over a pointer to a single object (not an array element). Its summary's loaded source is
// exact, (into 0 0 (loaded 1 0 exact)): the pointer is copied, not moved within its object, so the caller keeps it
// as it is. A moved loaded source would need it to point into a local array.
// EXIT: 0
// ALL: 0
struct Node { int v; };
struct Ref {
  Node *n;
  Ref() = default;
  Ref(Ref &&o) : n(o.n) { o.n = nullptr; }
};
int use(Node *x) {
  Ref a;
  a.n = x;
  Ref b(static_cast<Ref &&>(a));
  return b.n->v - 1;
}
int main() {
  Node x{1};
  return use(&x);
}
