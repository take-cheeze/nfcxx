/* The main of a lowered program with CRuby C extensions (README.md): it starts the runtime, binds the CRuby layer
 * (rb_cx_init), runs each extension's Init_ function in order, and then the program's top level. The extensions are named at
 * compile time: -DCX_INITS='X(escape) X(cxtest)' calls Init_escape and Init_cxtest. */
#include "../mrbrt.h"
#include "ruby/ruby.h"

#ifndef CX_INITS
#error "name the extensions' Init functions: -DCX_INITS='X(name) ...'"
#endif
#define X(name) void Init_##name(void);
CX_INITS
#undef X

extern void mrb_irep_0(MV *ret);

static void entry(MV *ret) {
  rb_cx_init();
#define X(name) Init_##name();
  CX_INITS
#undef X
  mrb_irep_0(ret);
}

int main(int argc, char **argv) {
  MV ret = MRBBC_NIL_INIT;
  if (argc < 1) return 2;
  mrbbc_progname = argv[0];
  mrbbc_set_args(argc, argv);
  mrbbc_run(entry, &ret);
  return 0;
}
