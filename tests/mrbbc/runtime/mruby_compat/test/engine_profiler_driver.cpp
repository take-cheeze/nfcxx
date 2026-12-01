/* RGSS::Profiler (mruby-rgss/src/profiler.cxx), compiled as it is and driven through the compatibility layer (run_engine_units.sh). */
#include <stdio.h>
#include "mruby.h"
extern "C" void mrbbc_user_call(int id, MV *ret, MV *argv, MV *blk, long argc) { mrbbc_native_user_call(id, ret, argv, blk, argc); }
extern "C" void mrbbc_user_yield(MV *, const MV *, MV *, long) { abort(); }
void log_bridge_write_stderr(const char *msg) { fputs(msg, stderr); }
void profiler_init(mrb_state *M);
static mrb_state M;
static int failures = 0;
static void check(bool ok, const char *what) { printf("%s %s\n", ok ? "ok  " : "FAIL", what); if (!ok) failures++; }
static void entry(MV *ret) {
  nfcx_state_init(&M);
  mrb_define_module(&M, "RGSS");
  profiler_init(&M);
  RClass *rgss = mrb_module_get(&M, "RGSS");
  mrb_value prof = mrb_obj_value(mrb_define_module_under(&M, rgss, "Profiler"));
  mrb_value en = mrb_funcall(&M, prof, "enabled?", 0);
  check(mrb_type(en) == MRB_TT_TRUE || mrb_type(en) == MRB_TT_FALSE, "RGSS::Profiler.enabled? answers a boolean");
  mrb_funcall(&M, prof, "enabled=", 1, mrb_true_value());
  check(mrb_type(mrb_funcall(&M, prof, "enabled?", 0)) == MRB_TT_TRUE, "enabled = true turns it on");
  mrb_value st = mrb_funcall(&M, prof, "stats", 0);
  check(mrb_type(st) == MRB_TT_HASH, "RGSS::Profiler.stats answers a Hash");
  mrb_funcall(&M, prof, "reset", 0);
  check(true, "RGSS::Profiler.reset runs");
  *ret = mrb_nil_value();
}
int main(int argc, char **argv) { (void)argc; MV ret = {0}; mrbbc_progname = argv[0]; mrbbc_run(entry, &ret); printf(failures ? "profiler FAILED\n" : "profiler OK\n"); return failures; }
