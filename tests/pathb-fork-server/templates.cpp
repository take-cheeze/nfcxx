#include <vector>
#include <string>
template <class T, int N> struct Fixed { T a[N]; T sum() const { T s{}; for (const T &x : a) s += x; return s; } };
template <class... A> auto all(A... a) { return (a + ... + 0); }
template <class T> struct Kind { static constexpr int id = 0; };
template <class T> struct Kind<std::vector<T>> { static constexpr int id = 1; };
template <class T> concept Sized = requires(T t) { t.size(); };
int size_of(Sized auto const &t) { return (int)t.size(); }
int main() {
  Fixed<std::string, 2> f{{"x", "y"}};
  std::vector<long> v(3, 4);
  auto l = [&](auto k) { return k + size_of(v); };
  return all(1, 2, 3) + Kind<std::vector<int>>::id + l(1) + (int)f.sum().size();
}
