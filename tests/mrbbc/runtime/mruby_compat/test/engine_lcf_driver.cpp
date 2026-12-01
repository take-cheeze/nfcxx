/* the LCF gem (mruby-lcf/src/lcf.cxx), compiled as it is: its CP932 codec round-trips a character (run_engine_units.sh). */
#include <stdio.h>
#include <string.h>
#include "mruby.h"
extern "C" void mrbbc_user_call(int id, MV *ret, MV *argv, MV *blk, long argc) { mrbbc_native_user_call(id, ret, argv, blk, argc); }
extern "C" void mrbbc_user_yield(MV *, const MV *, MV *, long) { abort(); }
extern "C" void mrb_mruby_lcf_gem_init(mrb_state *M);
static mrb_state M;
static int failures = 0;
static void check(bool ok, const char *what) { printf("%s %s\n", ok ? "ok  " : "FAIL", what); if (!ok) failures++; }
static void entry(MV *ret) {
  nfcx_state_init(&M);
  mrb_mruby_lcf_gem_init(&M);
  mrb_value lcf = mrb_obj_value(mrb_module_get(&M, "LCF"));
  const char cp[] = "\x82\xa0";
  mrb_value out = mrb_funcall(&M, lcf, "cp932_to_utf8", 1, mrb_str_new(&M, cp, 2));
  check(RSTRING_LEN(out) == 3 && memcmp(RSTRING_PTR(out), "\xe3\x81\x82", 3) == 0, "cp932_to_utf8(82 A0) is UTF-8 E3 81 82");
  mrb_value back = mrb_funcall(&M, lcf, "utf8_to_cp932", 1, out);
  check(RSTRING_LEN(back) == 2 && memcmp(RSTRING_PTR(back), cp, 2) == 0, "utf8_to_cp932 gives 82 A0 back");
  *ret = mrb_nil_value();
}
int main(int argc, char **argv) { (void)argc; MV ret = {0}; mrbbc_progname = argv[0]; mrbbc_run(entry, &ret); printf(failures ? "lcf FAILED\n" : "lcf OK\n"); return failures; }
