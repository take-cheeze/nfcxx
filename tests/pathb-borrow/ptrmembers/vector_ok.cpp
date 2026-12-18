// The member points to an element of a vector: the vector's loan lives as long as the object is used.
// EXIT: 0
// DIAG: ok: local lifetime checks passed
// ALL: 3
#include <vector>
struct N { int v; };
struct H {
  N *head;
  int first() const { return head->v; }
};
int main() {
  std::vector<N> v(2);
  H h{&v[0]};
  return h.first();
}
