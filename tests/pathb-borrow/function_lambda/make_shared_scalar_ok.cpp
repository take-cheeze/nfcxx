// EXIT: 0
#include <memory>
static int f() { auto p = std::make_shared<int>(5); return *p; }
int main() { return f() == 5 ? 0 : 1; }
