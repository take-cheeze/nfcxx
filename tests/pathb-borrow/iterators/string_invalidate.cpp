// EXIT: 1
// DIAG: main: loan-conflict: s (&_ZNSt7__cxx1112basic_stringIcSt11char_traitsIcESaIcEE5beginEv#1)
// push_back inside a range-based for over the same string: the push may reallocate the bytes the iterators point into.
#include <string>
int main() {
  std::string s("ab");
  int n = 0;
  for (char c : s) {
    s.push_back(c);
    n += c;
  }
  return n;
}
