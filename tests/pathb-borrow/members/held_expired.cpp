// A reference member bound to a vector element: a push_back may move the elements, so the method's write through the
// member after it needs the element loan the push_back conflicts with.
// EXIT: 1
// DIAG: loan-conflict: xs
// ALL: 1
#include <vector>
struct Inc {
  int &r;
  void bump() { r++; }
};
int main() {
  std::vector<int> xs;
  xs.push_back(1);
  Inc inc = {xs[0]};
  xs.push_back(2);
  inc.bump();
  return xs[0];
}
