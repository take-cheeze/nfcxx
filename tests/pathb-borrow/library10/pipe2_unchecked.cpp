// EXIT: 1
// DIAG: uninitialized: p
// pipe2 writes the descriptors only where it returns zero: a read without the test is reported.
#include <fcntl.h>
#include <unistd.h>
int main() { int p[2]; pipe2(p, O_CLOEXEC); return p[0]; }
