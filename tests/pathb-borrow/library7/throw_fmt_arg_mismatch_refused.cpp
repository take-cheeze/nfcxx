// EXIT: 3
// DIAG: refused: calls require lifetime/effect contracts
// __throw_out_of_range_fmt has no contract: its format is not checked against its arguments (%s with an int).
#include <string>
#include <stdexcept>
static int f() { int n = 5; try { std::__throw_out_of_range_fmt("%s", n); } catch (std::exception &) {} return 0; }
int main() { return f(); }
