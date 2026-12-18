// EXIT: 1
// DIAG: loan-conflict
// insert may reallocate: a reference to a character that is still used conflicts with the write.
#include <string>
static int f() {
  std::string a("12");
  char &c = a[0];
  a.insert(a.begin(), 'x');
  return c;
}
int main() { return f(); }
