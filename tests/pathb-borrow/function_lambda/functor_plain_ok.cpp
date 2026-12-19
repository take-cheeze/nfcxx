// EXIT: 0
// A functor object with plain data members is as safe as a lambda.
#include <functional>
struct Add { int k; int operator()(int a) const { return a + k; } };
static std::function<int(int)> make() { Add a{4}; return a; }
int main() { return make()(1) == 5 ? 0 : 1; }
