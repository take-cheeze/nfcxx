// EXIT: 1
// DIAG: it_then_element: loan-conflict
// DIAG: element_then_it: loan-conflict
// DIAG: data_then_element: loan-conflict
// A live iterator or data() pointer against an element reference, in either order.
#include <vector>
extern "C" int it_then_element() {
  std::vector<int> v;
  v.push_back(1);
  v.push_back(2);
  auto it = v.begin();
  int &a = v[1];
  a = 3;
  return *it;
}
extern "C" int element_then_it() {
  std::vector<int> v;
  v.push_back(1);
  v.push_back(2);
  int &a = v[1];
  auto it = v.begin();
  *it = 3;
  return a;
}
extern "C" int data_then_element() {
  std::vector<int> v;
  v.push_back(1);
  v.push_back(2);
  int *d = v.data();
  int &a = v[1];
  a = 3;
  return *d;
}
int main() { return it_then_element() + element_then_it() + data_then_element(); }
