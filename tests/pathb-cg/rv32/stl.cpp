// C++ for --target=rv32, rv32i: the standard containers, virtual calls, thread_local, soft float (cross.sh).
#include <cstdio>
#include <cstdint>
#include <vector>
#include <algorithm>
#include <string>
#include <array>
#include <memory>
struct Shape { virtual ~Shape() = default; virtual int area() const = 0; };
struct Rect : Shape { int w, h; Rect(int w, int h) : w(w), h(h) {} int area() const override { return w * h; } };
template <class T, int N> T dot(const std::array<T, N> &a, const std::array<T, N> &b) { T s{}; for (int i = 0; i < N; i++) s += a[i] * b[i]; return s; }
thread_local int counter = 5;
int main() {
  std::vector<std::unique_ptr<Shape>> v;
  for (int i = 1; i < 20; i++) v.push_back(std::make_unique<Rect>(i, 21 - i));
  std::sort(v.begin(), v.end(), [](const auto &a, const auto &b) { return a->area() < b->area(); });
  int64_t total = 0; for (auto &p : v) total = total * 3 + p->area();
  std::string s = "rv"; s += std::to_string(total); counter += (int)s.size();
  std::array<int16_t, 64> a{}, b{}; for (int i = 0; i < 64; i++) a[i] = i * 3 - 90, b[i] = 77 - i;
  std::array<float, 4> x{1.5f, 2, 3, 4};
  std::printf("%s %d %d %d %d\n", s.c_str(), counter, v.front()->area(), dot<int16_t, 64>(a, b), (int)(dot<float, 4>(x, x) * 100));
}
