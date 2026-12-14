[[nfcxx::unchecked]] int bad() { int *p; { int x = 1; p = &x; } return *p; }
int main() { return bad() == 1 ? 0 : 0; }
