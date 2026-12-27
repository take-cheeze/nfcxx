#include <map>
#include <functional>
#include <iostream>
#include <sstream>
#include <memory>
#include <algorithm>
#include <regex>
template<class... T> auto sum(T... t) { int r = 0; int d[] = { (r += (int)t, 0)... }; (void)d; return r; }
struct B { virtual ~B() {} virtual int f() const { return 1; } };
struct D : virtual B { std::string s; int f() const override { return sum(1, 2.0, 'c'); } };
int main() {
  std::map<std::string, std::function<int(int)>> m;
  m["a"] = [&](int x) { return x + (int)m.size(); };
  auto p = std::make_shared<D>();
  try { std::ostringstream o; o << p->f() << m.at("b")(3); std::cout << o.str(); } catch (const std::exception &e) { std::cerr << e.what(); }
  std::regex r("a(b|c)*"); return std::regex_match("abc", r) ? 0 : 1;
}
