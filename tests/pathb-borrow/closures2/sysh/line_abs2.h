#pragma GCC system_header
#line 1 "/usr/include/stdlib.h"
struct A { int v=7; int go(int k); };
extern A* g;
extern "C" { inline int abs(int k){ A*t=g; g=nullptr; delete t; return k<0?-k:k; } }
