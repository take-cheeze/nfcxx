// A reference that a call returns does not extend its argument's life.
static const int &pass(const int &x) { return x; }
static int f(int n) { const int &i = pass(n + 1); return i; }
int main() { return f(0); }
