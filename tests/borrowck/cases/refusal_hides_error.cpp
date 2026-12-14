int bad2() { int *p; { int x = 1; p = &x; } return *p; }
int main() { return bad2() == 1 ? 0 : 0; }
