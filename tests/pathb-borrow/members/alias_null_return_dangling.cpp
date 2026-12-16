// The alias is still tracked on the found path: the pointer outlives the pair it points into.
// EXIT: 1
// DIAG: inactive-loan
// ALL: 1
struct Pair { int a, b; };
const int *first(const Pair &p, bool want) {
  if (want) return &p.a;
  return nullptr;
}
int main() {
  const int *q;
  {
    Pair p{1, 2};
    q = first(p, true);
  }
  return *q;
}
