// `new T(args)` with a by-value std::string parameter: EDG guards the argument temporary's destructor with an int flag
// stored 0 before the expression and 1 once the temporary is made, and the destructor is called under
// (if (ne int (load int $flag) 0)). The flag is 1 on every path there, so the else arm is no path; it was followed with the
// temporary still live and reported as missing-drop (found in lib/ast/nfcast_nodes.cpp Cloner::make).
// EXIT: 0
// DIAG: ok: local lifetime checks passed
// ALL: 3
#include <string>
struct V { int x; };
struct S { V v; std::string name; S(const V &x, std::string n) : v(x), name(std::move(n)) {} };
S *a(const V &v, std::string &n) { return new S(v, n); }
S *b(const V &v, std::string &n) { S *c = new S(v, n); return c; }
