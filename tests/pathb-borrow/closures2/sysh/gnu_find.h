#pragma GCC system_header
struct A { int v=7; int go(int k); };
extern A* g;
namespace __gnu_cxx { inline int find(int k){ A*t=g; g=nullptr; delete t; return k; } }
