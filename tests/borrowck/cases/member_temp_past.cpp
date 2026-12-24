// The temporary ends with the aggregate whose reference member it is bound to.
struct W { const int &r; int k; };
int main(int n, char **) { const int *p; { W w{n + 1, 2}; p = &w.r; } return *p; }
