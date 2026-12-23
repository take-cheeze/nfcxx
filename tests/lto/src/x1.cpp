// unit 1 of the C++ program (tests/lto/run.sh): main, an exception thrown by unit 2, a class template and an inline
// function with a local static that both units instantiate.
#include <cstdio>
#include <stdexcept>
#include <string>
#include <vector>
#include "x.hpp"
namespace { int local(int x) { return x + 1; } std::string tag = "x1"; }
int main() {
  int ok = 1;
  ok &= sum_to(10) == 55;
  ok &= local(1) == 2;
  ok &= next_id() == 1 && unit2_next_id() == 2 && next_id() == 3;
  Box<int> b{20};
  ok &= b.twice() == 40 && unit2_box() == 14;
  ok &= describe("lto") == "x2:lto" && tag == "x1";
  try { fail_in_unit2(3); ok = 0; } catch (const std::runtime_error &e) { ok &= std::string(e.what()) == "unit2: 3"; }
  std::vector<int> v = make_vector(4);
  ok &= v.size() == 4 && v[3] == 9;
  std::printf("%s\n", ok ? "all checks passed" : "a check failed");
  return ok ? 0 : 1;
}
