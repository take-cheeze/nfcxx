// EXIT: 3
// DIAG: refused: a function that holds a closure over this
// A __attribute__((weak)) helper is replaced at link time by a strong definition of another unit: it is may-free whatever its body says.
#include <functional>
#include <string>
#include <vector>
#include <algorithm>
#include <numeric>
#include <cstdint>
#include <cstring>
#include <cmath>
struct A { int v = 7; std::vector<int> xs{3,1,2,5,4}; std::string s="abcdef"; int go(); };
__attribute__((weak)) void helper() {}
int A::go() {
 auto f=[this](){return v;}; helper(); return f();
}
