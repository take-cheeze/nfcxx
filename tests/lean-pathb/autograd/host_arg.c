/* Like host.c, but the program text is the first argument and the module and runtime are linked in: the form the
 * WebAssembly (WASI) build is run in, where a file system is one more thing to set up. Prints what
 * leanrt_call_string returns. */
#include <stdio.h>
#include <string.h>

char *leanrt_call_string(const char *in, size_t n, size_t *out_len);
void leanrt_free_string(char *s);
const char *leanrt_last_panic(void);

int main(int argc, char **argv) {
  const char *text = argc > 1 ? argv[1] : "";
  size_t len = 0;
  char *out = leanrt_call_string(text, strlen(text), &len);
  if (!out) { fprintf(stderr, "call failed: %s\n", leanrt_last_panic()); return 1; }
  fwrite(out, 1, len, stdout);
  putchar('\n');
  leanrt_free_string(out);
  return 0;
}
