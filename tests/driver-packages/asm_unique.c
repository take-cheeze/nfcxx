/* %= is a number of its own for each asm statement, also over the functions of a unit */
#define INC(p) __asm__ __volatile__("\n.Lasm_%=_top:\taddl $1,(%0)\n\tjc .Lasm_%=_top" : : "r"(p) : "memory", "cc")
void f(int *p) { INC(p); INC(p + 1); }
void g(int *p) { INC(p); }
int main(void) { int a[2] = {0, 0}; f(a); g(a); for (int i = 0; i < 3; i++) INC(a); return a[0] * 10 + a[1] - 51; }
