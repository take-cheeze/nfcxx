// The vector grows while the object that points to its first element is still used: the element moved.
// EXIT: 1
// DIAG: loan-conflict: v
// ALL: 1
#include <vector>
struct N { int v; };
struct H {
  N *head;
  int first() const { return head->v; }
};
int main() {
  std::vector<N> v(2);
  H h{&v[0]};
  v.push_back(N{3});
  return h.first();
}
