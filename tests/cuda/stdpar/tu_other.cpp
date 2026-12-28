#include <algorithm>
#include <execution>
static void fill(int *p, int n) { std::for_each_n(std::execution::par_unseq, p, n, [](int &x) { x = 2; }); }
void other(int *p, int n) { fill(p, n); }
