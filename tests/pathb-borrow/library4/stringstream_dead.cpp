// EXIT: 1
// DIAG: use-after-scope
// A stringstream that ended with its scope cannot be read with str() through a pointer kept past it.
#include <sstream>
#include <string>
static int f() {
  std::stringstream *q;
  {
    std::stringstream s;
    q = &s;
  }
  return (int)q->str().size();
}
int main() { return f(); }
