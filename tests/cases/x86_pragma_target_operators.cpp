// X86-ONLY: member operators and constructors under #pragma GCC target, as Highway's headers declare them
// EXPECT: 0
// GCC gives every function under the pragma its target options but never makes them function versions, so
// a compound assignment member operator is accepted (EDG's multiversioning rejected a "target" special function).
#pragma GCC push_options
#pragma GCC target("sse2,ssse3,sse4.1,sse4.2,popcnt,bmi,bmi2,lzcnt")
struct V {
  int v;
  V(int x) : v(x) {}
  V& operator*=(const V o) { return *this = V(v * o.v); }
  V& operator+=(const V o) { v += o.v; return *this; }
  bool operator==(const V o) const { return v == o.v; }
};
inline V operator+(V a, V b) { return V(a.v + b.v); }
#pragma GCC pop_options
int main(int argc, char**) {
  V a(argc + 2), b(4);  // 3, 4
  a *= b;               // 12
  a += V(1);            // 13
  return !(a + b == V(17));
}
