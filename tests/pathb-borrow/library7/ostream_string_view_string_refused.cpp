// EXIT: 3
// DIAG: refused: calls require lifetime/effect contracts
// Even a view of a string is refused: the inserter of a std::string_view has no contract.
#include <sstream>
#include <string>
#include <string_view>
static int f(std::ostream &o) { std::string s("abc"); o << std::string_view(s); return 0; }
int main() { std::ostringstream os; return f(os); }
