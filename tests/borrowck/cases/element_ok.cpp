// Elements of a container copied into the container itself, and variables that an `if` declares with no value: nothing may be reported.
#include <deque>
#include <string>
#include <vector>
int ok1(int n) { std::vector<int> v(3); int &r = v[0]; v.push_back(r); return v[0]; }
int ok2(int n) { std::vector<std::string> v(3); v.push_back(v[0]); v.push_back(std::move(v[1])); v.push_back(v.back()); v.emplace_back(v.front()); return v.size(); }
int ok3(int n) { std::deque<int> v(3); v.push_back(v[0]); v.push_front(v.back()); return v.size(); }
int ok4(int n) { std::vector<std::vector<int>> v(3, std::vector<int>(2, n)); v.push_back(v[n]); v[0].push_back(v[1][0]); v[0].push_back(v[0][0]); return v.size(); }
int ok5(int n) { std::vector<int> v(3); v.insert(v.begin(), v[1]); v.insert(v.end(), v.back()); v.resize(5, v[0]); v.assign(4, 1); return v.size(); }
int ok6(int n) { std::string s = "ab"; s.push_back(s[0]); s += s[1]; s.append(s); s += s; s.insert(0, s); return s.size(); }
struct P { std::vector<int> a; int s = 0; }; int ok7(int n) { P p; p.a.push_back(1); p.a.push_back(p.a[p.s]); return p.a.back(); }
struct F { __attribute__((noinline)) bool isnum(int a) const { return a > 1; } __attribute__((noinline)) long num(int a) const { return a; } };
int ok8(const F &f, int b) { if (long v; f.isnum(b) && ((v = f.num(b)) == 0xff || v == 6)) return v == 6 ? 1 : 2; return b; }
int ok9(const F &f, int b) { switch (int v; b) { case 6: if (f.isnum(b) && (v = f.num(b)) > 2) return v; break; default: v = 1; return v; } return 0; }
int main() {
  int t = 0;
  t += ok1(1);
  t += ok2(1);
  t += ok3(1);
  t += ok4(1);
  t += ok5(1);
  t += ok6(1);
  t += ok7(1);
  t += ok8(F(), 6) + ok9(F(), 6);
  return t != 0 ? 0 : 1;
}
