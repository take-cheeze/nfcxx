/* A host program for the library build of the autograd (scripts/lean-pathb-run.sh -l): it has no Lean runtime of
 * its own and calls the lowered `Nfcxx.Autograd.differentiateText` through leanrt_call_string, once per file. */
#include <stdio.h>
#include <stdlib.h>

char *leanrt_call_string(const char *in, size_t n, size_t *out_len);
void leanrt_free_string(char *s);
const char *leanrt_last_panic(void);

int main(int argc, char **argv) {
  for (int i = 1; i < argc; i++) {
    FILE *f = fopen(argv[i], "rb");
    if (!f) { perror(argv[i]); return 2; }
    static char buf[1 << 22];
    size_t n = fread(buf, 1, sizeof buf, f);
    fclose(f);
    size_t len = 0;
    char *out = leanrt_call_string(buf, n, &len);
    if (!out) { fprintf(stderr, "%s: call failed: %s\n", argv[i], leanrt_last_panic()); return 1; }
    printf("== %s\n", argv[i]);
    fwrite(out, 1, len, stdout);
    putchar('\n');
    leanrt_free_string(out);
  }
  return 0;
}
