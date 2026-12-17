// EXIT: 0
// A lambda without captures has an empty closure: nothing to keep.
#include <functional>
static std::function<int(int)> make() { return [](int a) { return a * 2; }; }
int main() { std::function<int(int)> f = make(); return f(2) == 4 ? 0 : 1; }
