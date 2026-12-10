/* driver: the main of a program lowered by tools/mrbbc. It runs the program's entry, mrb_irep_0, and prints the value the
 * program returns the way mruby's p prints it (nil, true, false or a decimal integer). C99. A program with a world image
 * (MRBBC_WORLD_RESTORE=FILE, or one linked into it: docs/notes/mrbbc-world-image.md) runs from the image instead: the world
 * its boot made is restored and its entry called, and the value is the entry's. */
#include <stdio.h>

#include "mrbrt.h"

extern void mrb_irep_0(MV *ret);

int main(int argc, char **argv) {
  MV ret = {0}; /* nil in every layout */
  if (argc < 1) return 2;
  mrbbc_progname = argv[0];
  mrbbc_set_args(argc, argv);
  if (!mrbbc_world_start(&ret)) mrbbc_run(mrb_irep_0, &ret);
  if (!mrbbc_top_exited()) mrbbc_print(&ret); /* a return out of a top-level block ends the program with no value */
  return 0;
}
