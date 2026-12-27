// Static variables of functions as template arguments: one name in two functions, or in two instances, is two arguments (Highway).
template<const int *P> struct T { __attribute__((noinline)) static int get(int k) { return P[0] + k; } };
template<class A> int f(A a) { static const int tab[2] = {sizeof(A), 2}; return T<tab>::get(1); }
template<class A> int g(A a) { static const int tab[2] = {sizeof(A) + 10, 2}; { static const int tab[1] = {50}; a += T<tab>::get(1); } return T<tab>::get(1) + a; }
int h() { static const int tab[1] = {100}; return T<tab>::get(1); }
int k() { static int tab[1] = {200}; auto l = [] { static int tab[1] = {300}; return T<tab>::get(0); }; return T<tab>::get(1) + l(); }
struct C { int m() { static const int q[1] = {7}; return T<q>::get(0); } };
int main() { return f(1) == 5 && f('c') == 2 && g(1) == 51 + 1 + 15 && g(1LL) == 52 + 19 && h() == 101 && k() == 501 && C().m() == 7 ? 0 : 1; }
