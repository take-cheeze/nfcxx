#include <cstdio>
template <class T> T h(int);
template <class T> struct S { static int v; int m() const; };
extern template int S<char>::v;
template <> int h<int>(int); template <> int S<int>::v; template <> int S<int>::m() const;
int main() { printf("%d %d %d %d\n", h<int>(1), S<int>::v, S<int>().m(), S<char>::v); }
