// The main of a program of tests/pathb-cg/cross.sh mips_psp under PPSSPP's headless emulator (psp-cc.rb, psp-run.sh): the test's own main is
// pathb_main. Its arguments come from NAME.args, a line each; what it writes goes to NAME.stdout and NAME.stderr, and its status to
// NAME.status, all on host0:, the directory of the program.
#include <pspkernel.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

PSP_MODULE_INFO("pathb_test", 0, 1, 0);
PSP_MAIN_THREAD_ATTR(THREAD_ATTR_USER | THREAD_ATTR_VFPU);
PSP_MAIN_THREAD_STACK_SIZE_KB(1024);
PSP_HEAP_SIZE_KB(-1024);

int pathb_main(int, char **);
void __real_exit(int);

void __wrap_exit(int status) {
  fflush(stdout);
  fflush(stderr);
  FILE *f = fopen("host0:/" NAME ".status", "w");
  if (f) fprintf(f, "%d\n", status & 255), fclose(f);
  __real_exit(status);
}

int main(void) {
  static char text[4096], *argv[64] = {NAME};
  int argc = 1;
  FILE *f = fopen("host0:/" NAME ".args", "r");
  if (f) {
    size_t n = fread(text, 1, sizeof text - 1, f);
    fclose(f);
    for (char *p = text; p < text + n && argc < 63;) {
      char *e = memchr(p, '\n', (size_t)(text + n - p));
      if (!e) break;
      *e = 0;
      argv[argc++] = p;
      p = e + 1;
    }
  }
  freopen("host0:/" NAME ".stdout", "w", stdout);
  freopen("host0:/" NAME ".stderr", "w", stderr);
  __wrap_exit(pathb_main(argc, argv));
  return 0;
}
