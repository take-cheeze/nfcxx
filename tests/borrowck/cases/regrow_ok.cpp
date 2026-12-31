// The valid neighbours of regrow_bad.cpp: the callee leaves the elements where they are, moves those of another container, or the
// pointer is taken again (or not used) after the call.
#include <string>
#include <vector>
__attribute__((noinline)) void grow(std::vector<int> &v) { v.push_back(0); }
__attribute__((noinline)) void set(std::vector<int> &v, int x) { v[0] = x; v.back() += x; }
__attribute__((noinline)) int sum(const std::vector<int> &v) { int s = 0; for (int x : v) s += x; return s; }
__attribute__((noinline)) void into(std::vector<int> &to, const std::vector<int> &from) { to.push_back(from[0]); }
struct Bag { std::vector<int> xs; int n = 0; };
__attribute__((noinline)) void count(Bag &b) { b.n = (int)b.xs.size(); }
__attribute__((noinline)) void upper(std::string &s) { for (char &c : s) if (c >= 'a' && c <= 'z') c = char(c - 32); }

int writes(int n) { std::vector<int> v(3, n); int *p = &v[0]; set(v, n); return *p; }
int reads(int n) { std::vector<int> v(3, n); int *p = &v[0]; return sum(v) + *p; }
int other(int n) { std::vector<int> v(3, n), k; int *p = &v[0]; into(k, v); return *p + k[0]; }
int again(int n) { std::vector<int> v(3, n); int *p = &v[0]; grow(v); p = &v[0]; return *p; }
int unused(int n) { std::vector<int> v(3, n); int *p = &v[0]; int x = *p; grow(v); return x + (int)v.size(); }
int member(int n) { Bag b; b.xs.assign(2, n); int *p = b.xs.data(); count(b); return *p + b.n; }
int text(int n) { std::string s(3, char('a' + n)); const char *p = s.c_str(); upper(s); return *p; }
int main() { return writes(1) + reads(1) + other(1) + again(1) + unused(1) + member(1) + text(1) == 1 + 4 + 2 + 1 + 5 + 3 + 'B' ? 0 : 1; }
