// Drives RGSS::Audio (mruby-rgss/src/audio.cxx) through its ROM table with the REAL SDL_mixer backend
// (src/sdl_audio.cxx) installed, then checks SDL_mixer's own state to confirm playback happened.
#include <stdio.h>
#include <stdlib.h>
#include <SDL2/SDL.h>
#include <SDL2/SDL_mixer.h>
#include "mruby.h"
extern "C" void mrbbc_user_call(int id, MV *ret, MV *argv, MV *blk, long argc) { mrbbc_native_user_call(id, ret, argv, blk, argc); }
extern "C" void mrbbc_user_yield(MV *, const MV *, MV *, long) { abort(); }
extern "C" void rgss_audio_init(void);
extern "C" void rgss_audio_shutdown(void);
void rgss_audio_define(mrb_state *M, RClass *rgss);
static mrb_state M;
static int failures = 0;
static const char *wav;
static void check(bool ok, const char *what) { printf("%s %s\n", ok ? "ok  " : "FAIL", what); if (!ok) failures++; }
static void entry(MV *ret) {
  nfcx_state_init(&M);
  RClass *rgss = mrb_define_module(&M, "RGSS");
  rgss_audio_define(&M, rgss);
  mrb_value audio = mrb_obj_value(mrb_define_module_under(&M, rgss, "Audio"));
  rgss_audio_init();
  int freq = 0, channels = 0; Uint16 fmt = 0;
  check(Mix_QuerySpec(&freq, &fmt, &channels) != 0, "SDL_mixer device opened (Mix_QuerySpec)");
  check(freq == 44100 && channels == 2, "device is 44100 Hz stereo");
  mrb_value midi = mrb_funcall(&M, audio, "_midi_available", 0);
  check(mrb_type(midi) == MRB_TT_INTEGER || mrb_type(midi) == MRB_TT_TRUE || mrb_type(midi) == MRB_TT_FALSE, "midi_available answers a value");
  mrb_funcall(&M, audio, "_bgm_play", 1, mrb_str_new_cstr(&M, wav));
  check(Mix_PlayingMusic() == 1, "BGM started a Mix_Music stream");
  SDL_Delay(400);  // let the mixer render audio before stopping
  mrb_funcall(&M, audio, "_bgm_stop", 0);
  check(Mix_PlayingMusic() == 0, "BGM stop halted the stream");
  mrb_funcall(&M, audio, "_se_play", 1, mrb_str_new_cstr(&M, wav));
  check(Mix_Playing(-1) >= 1, "SE occupies a mixer channel");
  SDL_Delay(400);
  mrb_funcall(&M, audio, "_se_stop", 0);
  check(Mix_Playing(-1) == 0, "SE stop frees every channel");
  rgss_audio_shutdown();
  check(Mix_QuerySpec(&freq, &fmt, &channels) == 0, "device closed on shutdown");
  *ret = mrb_nil_value();
}
int main(int argc, char **argv) {
  if (argc < 2) { fprintf(stderr, "usage: %s TONE.wav\n", argv[0]); return 2; }
  wav = argv[1];
  MV ret = {0};
  mrbbc_progname = argv[0];
  mrbbc_run(entry, &ret);
  printf(failures ? "real audio backend FAILED\n" : "real audio backend OK\n");
  return failures;
}
