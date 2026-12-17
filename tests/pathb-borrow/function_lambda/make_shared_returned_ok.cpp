// EXIT: 0
// The shared object of plain data outlives the function that made it.
#include <memory>
#include <string>
struct Q { std::string s; int n; Q(const std::string &s_, int n_) : s(s_), n(n_) {} };
static std::shared_ptr<Q> make() { std::string s = "abc"; return std::make_shared<Q>(s, 3); }
int main() { return make()->n == 3 ? 0 : 1; }
