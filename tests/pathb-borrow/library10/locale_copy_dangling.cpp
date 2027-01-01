// EXIT: 1
// DIAG: main: use-after-scope: loc
// A locale's copy constructor reads the other locale: one whose scope ended is still reported.
#include <locale>
int main() {
  const std::locale *p;
  {
    std::locale loc;
    p = &loc;
  }
  std::locale copy(*p);
  return 0;
}
