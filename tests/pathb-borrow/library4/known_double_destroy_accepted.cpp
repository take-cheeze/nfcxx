// EXIT: 0
// KNOWN LIMITATION (not a soundness goal of this batch): destroy_at on a heap element does not track the destroyed state, so a second destroy is accepted.
#include <memory>
#include <string>
static int f() { std::allocator<std::string> a; std::string* p = a.allocate(1); ::new (static_cast<void*>(p)) std::string(); std::destroy_at(p); std::destroy_at(p); a.deallocate(p,1); return 0; }
int main() { return f(); }
