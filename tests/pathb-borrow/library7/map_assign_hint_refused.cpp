// EXIT: 3
// DIAG: refused: calls require lifetime/effect contracts
// The hint overload insert_or_assign(const_iterator, key, value) has another arity than the contract's and stays refused.
#include <map>
static int f(std::map<int,int> &m) { auto it = m.begin(); m.insert_or_assign(it, 1, 2); return (int)m.size(); }
int main() { std::map<int,int> m; m[0]=0; return f(m); }
