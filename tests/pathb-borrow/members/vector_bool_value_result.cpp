// std::vector<bool>::operator[] const returns a bool by value, but its mangled name matches the system-effects template of
// std::vector<T>::operator[] const, whose contract returns an alias of an element. Once the front end gave the bit-reference
// structs a layout, that contract was applied and the result form was malformed IR (exit 2). A template that returns an alias
// does not describe a function whose result is not a pointer: the callee had no contract, so its caller was refused (exit 3). The eighth batch
// gives the const operator[] of std::vector<bool> a contract of its own (a scalar result: `(returns)`), so the caller is checked (exit 0).
// EXIT: 0
// ALL: 3
#include <vector>
int get(const std::vector<bool> &v) { return v[0] ? 1 : 0; }
int main() {
  std::vector<bool> v(2);
  return get(v);
}
