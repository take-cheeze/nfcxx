// A dynamic initializer's (constructor) function: its (constructor) head marks it, and is no statement.
// EXIT: 0
// DIAG:
// ALL: 0
static int seed() { return 7; }
int g = seed();
int main() { return g == 7 ? 0 : 1; }
