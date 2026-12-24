// x is set on one path to the read only.
static int f(int n) { int x; if (n > 0) x = n; return x; }
int main() { return f(1) - 1; }
