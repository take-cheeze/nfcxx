// EXIT: 0
// A std::function from the caller called with an aggregate result (a std::string through the result buffer) and with a
// const reference argument that is itself the caller's memory (a parameter).
#include <functional>
#include <string>
#include <vector>
std::string name(const std::function<std::string()> &f) { return f(); }
std::string label(const std::function<std::string(int)> &f, int x) { return f(x); }
bool each(const std::function<bool(const std::vector<int> &, int)> &f, const std::vector<int> &v) { return f(v, 1); }
int main() { return 0; }
