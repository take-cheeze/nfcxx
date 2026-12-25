// Values that keep the address of a temporary or of a local that ended, one in each function (tests/borrowck/run.sh lists them).
#include <algorithm>
#include <initializer_list>
#include <string>

struct P { int x, y; };
struct S { int *p; };

int list_assigned(int n) { std::initializer_list<int> l; l = {n, 2}; return *l.begin(); }
int partly_constant(int n) { const P *p = &static_cast<const P &>(P{n, 2}); return p->x; }
S in_struct(int n) { int k = n; S s; s.p = &k; return s; }
std::initializer_list<int> list_returned(int n) { return {n, 2}; }
auto by_reference(int n) { int k = n + 1; return [&k] { return k; }; }
int beside_volatile(int n) { int *p; { int k = n; p = &k; } return *p; }
static const int *first(std::initializer_list<int> l) { return l.begin(); }
int through_call(int n) { const int *p = first({n, 2}); return *p; }
static int sum(std::initializer_list<int> l) { int s = 0; for (int x : l) s += x; return s; }
int passed_late(int n) { std::initializer_list<int> l; l = {n, 2}; return sum(l); }
int temp_string(int n) { const char *p = std::string(40 + n, 'x').c_str(); return p[0]; }
int temp_in_arm(int n) { const char *p = n > 0 ? std::string(40 + n, 'x').c_str() : "y"; return p[0]; }
int temp_of_max(int n) { const int &r = std::max(n + 1, n + 2); return r; }
int one_reserve(int n) { std::string s(40 + n, 'x'); char &c = s[0]; s.reserve(1000); return c; }
int main() { volatile int r = 0; return r; } // (what is not checked here hides no error above)
