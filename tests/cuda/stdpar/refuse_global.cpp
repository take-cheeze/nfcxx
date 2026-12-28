// A loop that writes a host variable by name: the build refuses it, since the kernel would write its own copy.
#include <execution>
#include <algorithm>
#include <vector>
int hits;
int main() { std::vector<int> v(10); std::for_each(std::execution::par_unseq, v.begin(), v.end(), [](int &x) { x = hits; }); return v[0]; }
