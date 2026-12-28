// A const host object that a constructor fills at run time: the kernel's copy would stay zero, so the build refuses it.
#include <algorithm>
#include <execution>
#include <vector>
struct Scale { int k; __attribute__((noinline)) Scale() : k(3) {} };
const Scale scale;
int main() { std::vector<int> v(10, 1); std::for_each(std::execution::par_unseq, v.begin(), v.end(), [](int &x) { x *= scale.k; }); return v[0]; }
