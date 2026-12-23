// unit 2 of the C++ program
#include <stdexcept>
#include "x.hpp"
namespace { int local(int x) { return x * 3; } std::string tag = "x2"; }
int sum_to(int n) { int s = 0; for (int i = 1; i <= n; i++) s += i; return s + local(0); }
int unit2_next_id() { return next_id(); }
int unit2_box() { Box<int> b{7}; return b.twice(); }
std::string describe(const std::string &s) { return tag + ":" + s; }
void fail_in_unit2(int n) { throw std::runtime_error("unit2: " + std::to_string(n)); }
std::vector<int> make_vector(int n) { std::vector<int> v; for (int i = 0; i < n; i++) v.push_back(i * i); return v; }
