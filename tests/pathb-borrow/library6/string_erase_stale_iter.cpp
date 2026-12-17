// EXIT: 1
// DIAG: inactive-loan
// The erased position's iterator is not usable afterwards.
#include <string>
static int f() {
  std::string a("12");
  auto it = a.begin();
  a.erase(it);
  return *it;
}
int main() { return f(); }
