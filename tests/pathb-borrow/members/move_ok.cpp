// A move constructor copies its source's pointer member n and resets it, and leaves its own p null (a member it does
// not take over). Inference tries an into effect for each pointer member; p's fails at the return
// (contract-into-mismatch), so it drops that one and keeps n's. The moved-to object then holds the array
// (a pointer moved within its object, as a loaded source is, must point into a local array).
// EXIT: 0
// ALL: 0
struct Node { int v; };
struct Ref {
  Node *n;
  Node *p;
  Ref() = default;
  Ref(Ref &&o) : n(o.n), p(nullptr) { o.n = nullptr; }
};
int main() {
  Node xs[2] = {{1}, {2}};
  Ref a;
  a.n = xs;
  a.p = xs + 1;
  Ref b(static_cast<Ref &&>(a));
  return b.n->v - 1;
}
