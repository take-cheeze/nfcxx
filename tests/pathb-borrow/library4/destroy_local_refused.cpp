// EXIT: 3
// DIAG: refused: external-only call argument may name local storage
// std::destroy_at of a local object is refused: the destructor would run behind the checker's drop obligations (a double destruction
// at the end of the scope), so `heap` accepts external memory or memory a place owns, never a local.
#include <memory>
#include <string>
static int f() {
  std::string s("abc");
  std::destroy_at(&s);
  return 0;
}
int main() { return f(); }
