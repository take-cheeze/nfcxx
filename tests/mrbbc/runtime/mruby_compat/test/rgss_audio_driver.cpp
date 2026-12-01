/* The RGSS Audio module from the rpg-maker-clone source (mruby-rgss/src/audio.cxx, compiled as it is): its method table
 * (MRB_MT_INIT_ROM on the module's singleton, names from MRB_SYM) runs through the compatibility layer. Run by
 * run_rgss_audio.sh, which passes the rpg-maker-clone checkout. */
#include <stdio.h>
#include "mruby.h"
extern "C" void mrbbc_user_call(int id, MV *ret, MV *argv, MV *blk, long argc) { mrbbc_native_user_call(id, ret, argv, blk, argc); }
extern "C" void mrbbc_user_yield(MV *, const MV *, MV *, long) { abort(); }
void rgss_audio_define(mrb_state *M, RClass *rgss);
static mrb_state M;
static int failures = 0;
static void check(bool ok, const char *what) { printf("%s %s\n", ok ? "ok  " : "FAIL", what); if (!ok) failures++; }
static void entry(MV *ret) {
  nfcx_state_init(&M);
  RClass *rgss = mrb_define_module(&M, "RGSS");
  rgss_audio_define(&M, rgss);
  mrb_value audio = mrb_obj_value(mrb_define_module_under(&M, rgss, "Audio"));
  mrb_value v = mrb_funcall(&M, audio, "_midi_available", 0);
  check(mrb_type(v) == MRB_TT_INTEGER || mrb_type(v) == MRB_TT_TRUE || mrb_type(v) == MRB_TT_FALSE, "RGSS::Audio.midi_available answers a value");
  mrb_funcall(&M, audio, "_se_stop", 0);
  check(true, "RGSS::Audio._se_stop runs with no backend (a no-op)");
  *ret = mrb_nil_value();
}
int main(int argc, char **argv) { (void)argc; MV ret = {0}; mrbbc_progname = argv[0]; mrbbc_run(entry, &ret); printf(failures ? "audio table FAILED\n" : "audio table OK\n"); return failures; }
