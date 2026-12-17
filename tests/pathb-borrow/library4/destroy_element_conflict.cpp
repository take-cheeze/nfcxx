// EXIT: 1
// DIAG: loan-conflict
// std::destroy_at of an element the vector owns takes the element exclusively, so a reference to the same element that is still live
// conflicts with it (the destructor ends the object it refers to).
#include <memory>
#include <string>
#include <vector>
static int f() {
  std::vector<std::string> v(2);
  std::string &first = v[0];
  std::destroy_at(&v[0]);
  return (int)first.size();
}
int main() { return f() > 100 ? 1 : 0; }
