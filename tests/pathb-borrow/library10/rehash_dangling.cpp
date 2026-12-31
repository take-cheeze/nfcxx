// EXIT: 1
// DIAG: main: use-after-scope: p
// An unordered container's rehash policy (libstdc++.so) reads and writes the policy object: one whose scope ended is still reported.
#include <unordered_map>
int main() {
  std::__detail::_Prime_rehash_policy *q;
  {
    std::__detail::_Prime_rehash_policy p;
    q = &p;
  }
  return q->_M_need_rehash(8, 8, 1).first ? 0 : 1;
}
