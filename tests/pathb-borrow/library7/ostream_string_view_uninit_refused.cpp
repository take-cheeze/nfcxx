// EXIT: 3
// DIAG: refused: calls require lifetime/effect contracts
// Printing a std::string_view has no contract: a view of uninitialized bytes is refused (a byval-deep read does not check them).
#include <sstream>
#include <string_view>
static int f(std::ostream &o) { char buf[8]; std::string_view v(buf, 8); o << v; return 0; }
int main() { std::ostringstream os; return f(os); }
