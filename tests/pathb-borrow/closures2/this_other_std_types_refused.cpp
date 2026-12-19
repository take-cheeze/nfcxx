// EXIT: 3
// DIAG: refused:
// tuple, optional, bitset and variant operations are not plain.
#include <tuple>
#include <optional>
#include <bitset>
#include <variant>
struct A { int v = 7; int go(std::tuple<int,int>& t, std::optional<int>& o, std::bitset<8>& b, std::variant<int,double>& vr) {
  auto f = [this] { return v; };
  int r = std::get<0>(t) + (o ? *o : 0) + (int)b.count() + std::get<int>(vr);
  std::tie(r, r) = t;
  return f() + r; } };
int main() { A a; std::tuple<int,int> t; std::optional<int> o; std::bitset<8> b; std::variant<int,double> v; return a.go(t,o,b,v); }
