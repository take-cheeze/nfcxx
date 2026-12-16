// EXIT: 1
// DIAG: loan-conflict: v
// A string built from iterators of a vector that is pushed to while the iterators are still used by the constructor call: loan-conflict.
#include <string>
#include <vector>
static std::string build() {
  std::vector<char> v;
  v.push_back('a');
  std::vector<char>::iterator b = v.begin();
  std::vector<char>::iterator e = v.end();
  v.push_back('z');
  return std::string(b, e);
}
int main() { return build().size() > 100 ? 1 : 0; }
