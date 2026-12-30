// Only library members are taken: a first-party class whose non-const accessor does something the const one does not (here it
// counts) keeps its own summary, a write of the object, so a const view of its result is still an exclusive loan of the object.
// EXIT: 1
// DIAG: loan-conflict: b
// ALL: 1
struct Box {
  int v;
  int hits;
  int &first() { hits++; return v; }
  const int &first() const { return v; }
};
int f() {
  Box b{};
  const int &x = b.first();
  const int &y = b.first();
  return x + y + b.hits;
}
int main() { return f() - 2; }
