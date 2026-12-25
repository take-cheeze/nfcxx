// EXPECT: 42
// Types that have the same name and are not the same: classes local to functions, to a template's instances, to blocks and to
// unnamed namespaces' functions. Each is passed and returned by value with its own shape. (Path B took the shape of the last one of the
// name for all of them, so parts of the others were lost; two of the same shape gave the type after them a wrong one.)
template <class T> __attribute__((noinline)) T pass(T v) { v.a++; return v; }
template <class T> int one(T x) { struct R { T a; }; R r{x}; return (int)pass(r).a; }
template <class T> int two(T x) { struct R { T a; double b; }; R r{x, 2.0}; r = pass(r); return (int)(r.a + r.b); }
template <class T> int three(T x) { struct R { T a; int b[7]; }; R r{x, {1, 2, 3, 4, 5, 6, 7}}; r = pass(r); return (int)r.a + r.b[6]; }
static int blocks() {
  int s = 0;
  { struct R { char a; }; s += pass(R{1}).a; }
  { struct R { double a; long b; }; R r = pass(R{1.0, 3}); s += (int)r.a + (int)r.b; }
  { union R { long a; double b; }; s += (int)pass(R{1}).a; }
  return s;   // 2 + 5 + 2
}
namespace { struct After { long a, b; }; }
int main() {
  After q{1, 2};
  q = pass(q);
  return one(1) + two(3L) + three(5) + one(7L) + (int)(q.a * q.b) + blocks();   // 2 + 6 + 13 + 8 + 4 + 9
}
