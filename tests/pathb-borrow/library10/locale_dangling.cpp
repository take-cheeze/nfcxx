// EXIT: 1
// DIAG: main: use-after-scope: loc
// The locale contracts hide no lifetime of the program's own: a locale used after its scope ended is still reported.
#include <locale>
int main() {
  const std::locale *p;
  {
    std::locale loc;
    p = &loc;
  }
  return std::tolower('A', *p) - 'a';
}
