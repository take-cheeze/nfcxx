// A function of the program gives a vector (or a string) a new array while the caller holds a pointer to an element:
// each of these reads freed memory (docs/notes/pathb-borrowck.md, "Driver", "A callee that moves the elements").
#include <string>
#include <vector>
__attribute__((noinline)) void grow(std::vector<int> &v) { v.push_back(0); }
__attribute__((noinline)) void grow_twice(std::vector<int> &v, int n) { if (n > 0) grow(v); grow(v); }
struct Bag { std::vector<int> xs; int n = 0; };
__attribute__((noinline)) void add(Bag &b, int x) { b.xs.push_back(x); b.n++; }
__attribute__((noinline)) void more(std::string &s) { s += "a longer tail than the short buffer holds"; }
__attribute__((noinline)) void hand(std::vector<int> &to, std::vector<int> &from) { to = from; from.clear(); from.shrink_to_fit(); }

int direct(int n) { std::vector<int> v(3, n); int *p = &v[0]; grow(v); return *p; }
int nested(int n) { std::vector<int> v(3, n); int &r = v[1]; grow_twice(v, n); return r; }
int member(int n) { Bag b; b.xs.assign(2, n); int *p = b.xs.data(); add(b, n); return *p; }
int text(int n) { std::string s(1, char('a' + n)); const char *p = s.c_str(); more(s); return *p; }
int second(int n) { std::vector<int> v(3, n), k; int *q = v.data(); hand(k, v); return *q; }
int main() { return direct(1) + nested(2) + member(3) + text(4) + second(5); }
