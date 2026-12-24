// The second unit of tests/realworld/run_doctest.sh's -flto build: test cases that register themselves next to those of
// doctest_main.cpp, which has the library. All of them pass.
#include "doctest/doctest.h"
#include <stdexcept>
#include <string>

namespace {
struct Shape {
  virtual int area() const = 0;
  virtual ~Shape() = default;
};
struct Square : Shape {
  int n;
  explicit Square(int n) : n(n) {}
  int area() const override { return n * n; }
};
}  // namespace

TEST_CASE("unit 2: a virtual call") {
  Square s(5);
  const Shape *p = &s;
  CHECK(p->area() == 25);
}

TEST_CASE("unit 2: subcases and exceptions") {
  std::string x = "ab";
  SUBCASE("append") { x += "c"; }
  SUBCASE("insert") { x.insert(0, "c"); }
  CHECK(x.size() == 3);
  CHECK_THROWS_AS(throw std::runtime_error("unit 2"), std::runtime_error);
}
