// EXIT: 3
// DIAG: refused: calls require lifetime/effect contracts
// Printing a std::string_view has no contract: a view longer than its buffer is refused.
// string_view(ptr,n) with n past local array, printed
#include <sstream>
#include <string_view>
static int f(std::ostream &o) { char buf[4] = {'a','b','c','d'}; std::string_view v(buf, 4000); o << v; return 0; }
int main() { std::ostringstream os; return f(os); }
