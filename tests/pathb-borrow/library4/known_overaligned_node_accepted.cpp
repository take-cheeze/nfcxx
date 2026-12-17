// EXIT: 0
// KNOWN LIMITATION: _M_valptr and _S_key assume the value sits 32 bytes into the node (alignof(value_type) <= 32); an over-aligned value type is accepted unchecked, the contract cannot test alignof.
#include <map>
struct alignas(64) A { int x; };
static int f() { std::map<int,A> m; m[1]; return m.size(); }
int main() { return f(); }
