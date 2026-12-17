// EXIT: 3
// DIAG: refused: calls require lifetime/effect contracts
// A struct holding a std::string_view of a local std::string.
#include <memory>
#include <string>
#include <string_view>
struct V { std::string_view v; V(std::string_view v_) : v(v_) {} };
static std::shared_ptr<V> make() { std::string s = "abc"; return std::make_shared<V>(s); }
int main() { return (int)make()->v.size(); }
