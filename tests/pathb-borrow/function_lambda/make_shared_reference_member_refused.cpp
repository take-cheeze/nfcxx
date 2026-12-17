// EXIT: 3
// DIAG: refused: calls require lifetime/effect contracts
// A reference member is a pointer field: the argument's address is kept (the forwarding reference binds the local int).
#include <memory>
struct R { const int &r; R(const int &r_) : r(r_) {} };
static std::shared_ptr<R> make() { int x = 5; return std::make_shared<R>(x); }
int main() { return make()->r; }
