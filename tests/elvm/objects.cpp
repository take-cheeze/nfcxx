// EXPECT: 0
// OUT: circle 12 square 16 total 28
// OUT: 1 2 3 4 5 sum 15
// Classes with virtual functions, new and delete, a destructor that runs, templates and a std::array.
#include <cstdio>
#include <array>
struct Shape {
  virtual ~Shape() { ++destroyed; }
  virtual int area() const = 0;
  virtual const char* name() const = 0;
  static int destroyed;
};
int Shape::destroyed = 0;
struct Circle : Shape { int r; Circle(int r) : r(r) {} int area() const override { return 3 * r * r; } const char* name() const override { return "circle"; } };
struct Square : Shape { int s; Square(int s) : s(s) {} int area() const override { return s * s; } const char* name() const override { return "square"; } };
template <class T, unsigned long N> T sum(const std::array<T, N>& a) { T s{}; for (auto v : a) s += v; return s; }
int main() {
  Shape* shapes[2] = {new Circle(2), new Square(4)};
  int total = 0;
  for (Shape* s : shapes) { printf("%s %d ", s->name(), s->area()); total += s->area(); }
  printf("total %d\n", total);
  for (Shape* s : shapes) delete s;
  std::array<int, 5> v{1, 2, 3, 4, 5};
  for (int x : v) printf("%d ", x);
  printf("sum %d\n", sum(v));
  return Shape::destroyed == 2 ? 0 : 1;
}
