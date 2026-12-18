// EXIT: 3
// DIAG: refused: calls require lifetime/effect contracts
// __throw_out_of_range_fmt with a format that wants more arguments than given is refused.
#include <string>
#include <stdexcept>
static int f() { try { std::__throw_out_of_range_fmt("%s %s %zu"); } catch (std::exception &) {} return 0; }
int main() { return f(); }
