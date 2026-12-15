// EXIT: 3
// DIAG: refused: external-only call argument may name local storage
// An iterator of a map parameter kept across erase() through the parameter's loan: the function gets no closed
// summary (its body mutates memory it also holds an iterator into), so the call is refused, as a vector's is.
#include <map>
static int f(std::map<int, int> &m) {
  auto it = m.find(1);
  m.erase(2);
  return it->second;
}
int main() {
  std::map<int, int> m;
  m[1] = 1;
  return f(m);
}
