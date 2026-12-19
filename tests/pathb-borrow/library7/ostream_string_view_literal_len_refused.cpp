// EXIT: 3
// DIAG: refused: calls require lifetime/effect contracts
// Printing a std::string_view("abc", 100) is refused.
#include <sstream>
#include <string_view>
static int f(std::ostream &o) { std::string_view v("abc", 100); o << v; return 0; }
int main() { std::ostringstream os; return f(os); }
