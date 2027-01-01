// The same with the characters of a std::string, read after the string's scope.
// EXIT: 3
// DIAG: refused: external-only call argument that the callee may keep names memory a place owns
// ALL: 3
#include <string>
struct V { [[nfcxx::external]] const char *o; };
void set(V &v, const char *g) { v.o = g; }
int main() {
  V v;
  { std::string a("hello, a string that is long enough for the heap"); set(v, a.data()); }
  return v.o[0];
}
