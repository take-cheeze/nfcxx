// EXIT: 3
// DIAG: refused: calls require lifetime/effect contracts
// A pointer argument is not described even when the object built is plain (the contract reads scalars, literals and plain values).
#include <memory>
#include <string>
static int f() { std::string s = "abc"; const char *p = s.c_str(); auto q = std::make_shared<std::string>(p); return (int)q->size(); }
int main() { return f(); }
