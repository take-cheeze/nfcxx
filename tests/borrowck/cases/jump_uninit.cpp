// The jump to the case passes the declaration, and nothing sets x.
static int f(int n) { int s = 0; switch (n) { int x; case 0: s += x; } return s; }
int main() { return f(0); }
