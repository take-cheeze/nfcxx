// The temporary ends where the reference bound to it does.
static int f(int n) { const int *p; { const int &i = n + 1; p = &i; } return *p; }
int main() { return f(0); }
