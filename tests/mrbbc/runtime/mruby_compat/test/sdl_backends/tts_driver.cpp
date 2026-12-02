// Drives RGSS::Tts (mruby-rgss/src/tts.cxx) through its ROM table with the REAL VOICEVOX CORE backend
// (src/voicevox_tts.cxx, Zundamon style 3) and the real SDL_mixer audio device, then checks playback.
#include <stdio.h>
#include <stdlib.h>
#include <SDL2/SDL.h>
#include <SDL2/SDL_mixer.h>
#include "mruby.h"
extern "C" void mrbbc_user_call(int id, MV *ret, MV *argv, MV *blk, long argc) { mrbbc_native_user_call(id, ret, argv, blk, argc); }
extern "C" void mrbbc_user_yield(MV *, const MV *, MV *, long) { abort(); }
extern "C" void rgss_audio_init(void);
extern "C" void rgss_audio_shutdown(void);
extern "C" void rgss_tts_init(int style_id, double speed_scale, double pitch_scale, double intonation_scale, double volume_scale);
extern "C" void rgss_tts_shutdown(void);
void rgss_audio_define(mrb_state *M, RClass *rgss);
void rgss_tts_define(mrb_state *M, RClass *rgss);
static mrb_state M;
static int failures = 0;
static void check(bool ok, const char *what) { printf("%s %s\n", ok ? "ok  " : "FAIL", what); fflush(stdout); if (!ok) failures++; }
static void entry(MV *ret) {
  nfcx_state_init(&M);
  RClass *rgss = mrb_define_module(&M, "RGSS");
  rgss_audio_define(&M, rgss);
  rgss_tts_define(&M, rgss);
  mrb_value tts = mrb_obj_value(mrb_define_module_under(&M, rgss, "Tts"));
  rgss_audio_init();
  rgss_tts_init(3, 1.0, 1.0, 1.0, 1.0);
  mrb_value avail = mrb_funcall(&M, tts, "available?", 0);
  check(mrb_test(avail), "RGSS::Tts.available? is true with the VOICEVOX CORE stack installed");
  mrb_funcall(&M, tts, "speak", 1, mrb_str_new_cstr(&M, "こんにちは、テストです"));
  check(Mix_Playing(-1) >= 1, "speak put a synthesized utterance on a mixer channel");
  SDL_Delay(3000);  // let the synthesized speech play through the mixer
  mrb_funcall(&M, tts, "stop", 0);
  check(Mix_Playing(-1) == 0, "stop halts the utterance");
  rgss_tts_shutdown();
  rgss_audio_shutdown();
  *ret = mrb_nil_value();
}
int main(int argc, char **argv) { (void)argc; (void)argv; MV ret = {0}; mrbbc_progname = argv[0]; mrbbc_run(entry, &ret); printf(failures ? "real TTS backend FAILED\n" : "real TTS backend OK\n"); return failures; }
