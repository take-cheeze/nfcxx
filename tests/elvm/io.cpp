// EXPECT: 0
// IN: Hello ELVM
// OUT: MVLE OLLEH
// OUT: 10 bytes
// stdin through getchar (ELVM's getc gives 0 at the end of the input), malloc and realloc.
#include <cstdio>
#include <cstdlib>
#include <cctype>
int main() {
  size_t cap = 2, n = 0;
  char* buf = (char*)malloc(cap);
  for (int c; (c = getchar()) != EOF && c != '\n';) {
    if (n + 1 == cap) buf = (char*)realloc(buf, cap *= 2);
    buf[n++] = (char)c;
  }
  for (size_t i = n; i-- > 0;) putchar(buf[i] >= 'a' && buf[i] <= 'z' ? buf[i] - 32 : buf[i]);
  printf("\n%zu bytes\n", n);
  free(buf);
  return 0;
}
