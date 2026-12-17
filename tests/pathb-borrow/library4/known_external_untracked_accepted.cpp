// EXIT: 0
// KNOWN LIMITATION: external memory is not lifetime tracked: a use after delete, and a shared_ptr of a global (whose deleter would delete it), are accepted, as for unique_ptr.
#include <memory>
static int f() { int* p = new int(1); delete p; return *p; }
static int g() { static int gl; std::shared_ptr<int> s(&gl); return 0; }
int main() { return f()+g(); }
