/* The entry of the native mrbc_rb (docs/notes/mrbc-rb-native.md): uv_driver.c's, with Prism's native methods installed before
 * the program's top level runs. The program's last value (MrbcRb::Cli.run's, main.rb) is the process status. C99. */
#include "mrbrt.h"
#include "prism_native.h"

extern void mrb_irep_0(MV *ret);

static void entry(MV *ret) {
  prism_native_install();
  mrb_irep_0(ret);
}

int main(int argc, char **argv) {
  MV ret = {0};
  if (argc < 1) return 2;
  mrbbc_progname = argv[0];
  mrbbc_set_args(argc, argv);
  mrbbc_run(entry, &ret);
  return (int)mrbbc_int_require(&ret);
}
