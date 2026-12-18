// EXIT: 3
// DIAG: refused: a function that holds a closure over this
// vector<int>::push_back may allocate and free through a replaced operator delete: allocating members are may-free.
#include <vector>
struct A { int v = 7; int go(); };
int A::go() { auto f = [this]() { return v; }; std::vector<int> w; w.push_back(1); w.push_back(2); w.push_back(3); return f(); }
