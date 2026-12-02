#!/usr/bin/env bash
# The desktop SDL audio, window/input/title bridge and VOICEVOX TTS backends compiled from the rpg-maker-clone
# sources and run for real: SDL_mixer through the dummy audio driver, the SDL window under Xvfb, and xdotool
# supplying the window title lookup and the key presses. The TTS part needs the VOICEVOX CORE assets
# (scripts/download/voicevox-zundamon.bash in rpg-maker-clone) and is skipped without them.
#   usage: run_sdl_backends.sh RPG_MAKER_CLONE_DIR
set -eu
here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../../../../../.." && pwd)
rt=$root/tests/mrbbc/runtime
rpg=${1:-${RPG_MAKER_CLONE:?usage: run_sdl_backends.sh RPG_MAKER_CLONE_DIR}}
for tool in pkg-config xvfb-run xdotool; do
  command -v "$tool" >/dev/null || { echo "missing $tool (apt: xvfb x11-utils xdotool libsdl2-dev libsdl2-mixer-dev)"; exit 1; }
done
pkg-config --exists sdl2 SDL2_mixer || { echo "missing SDL2 / SDL2_mixer development files"; exit 1; }
onig_out=$("$rt/onigmo.sh") || exit 1
onig_inc=$(printf '%s\n' "$onig_out" | sed -n 1p)
onig_lib=$(printf '%s\n' "$onig_out" | sed -n 2p)
work=$(mktemp -d "${TMPDIR:-/tmp}/sdl-backends.XXXXXX")
trap 'rm -rf "$work"' EXIT
# ng-log is not packaged here; the backends only use LOG(severity) << ..., which this stands in for.
mkdir -p "$work/shim/ng-log"
printf '%s\n' '#pragma once' '#include <iostream>' '#define LOG(sev) std::cerr << "[" #sev "] "' > "$work/shim/ng-log/logging.h"
cxx=${CXX:-g++}
cflags="-std=c++17 -w -I$work/shim -I$rt/mruby_compat -I$rt -I$rpg/include -I$rpg/mruby-rgss/src $(pkg-config --cflags sdl2 SDL2_mixer)"
libs="$(pkg-config --libs sdl2 SDL2_mixer) -ldl -lm -lpthread"
obj() { "$cxx" $cflags -c "$1" -o "$work/$2.o"; }
obj "$rpg/mruby-rgss/src/audio.cxx" audio
obj "$rpg/src/sdl_audio.cxx" sdl_audio
obj "$rpg/mruby-rgss/src/profiler.cxx" profiler
obj "$rpg/mruby-rgss/src/log_bridge.cxx" log_bridge
cc -std=c99 -w -DMRBBC_VALUE=8 -DMRBBC_GC_CONSERVATIVE=1 -I"$onig_inc" -c "$rt/mrbrt.c" -o "$work/mrbrt.o"
obj "$rpg/src/sdl_input.cxx" sdl_input
obj "$rpg/mruby-rgss/src/input_bridge.cxx" input_bridge
obj "$rpg/src/window_title.cxx" sdl_window_title
obj "$rpg/mruby-rgss/src/window_title.cxx" gem_window_title
obj "$here/audio_driver.cpp" audio_driver
obj "$here/window_input_driver.cpp" window_driver
"$cxx" "$work/audio_driver.o" "$work/audio.o" "$work/sdl_audio.o" "$work/profiler.o" "$work/log_bridge.o" \
  "$work/mrbrt.o" $onig_lib $libs -o "$work/audio_backend"
"$cxx" "$work/window_driver.o" "$work/sdl_input.o" "$work/input_bridge.o" "$work/sdl_window_title.o" \
  "$work/gem_window_title.o" "$work/log_bridge.o" "$work/mrbrt.o" $onig_lib $libs -o "$work/window_backend"
# A test tone for the audio stage: 0.5 s, 440 Hz, stereo 16-bit.
python3 - "$work/tone.wav" <<'PY'
import math, struct, sys, wave
w = wave.open(sys.argv[1], 'wb'); w.setnchannels(2); w.setsampwidth(2); w.setframerate(44100)
w.writeframes(b''.join(struct.pack('<hh', *((int(8000 * math.sin(2 * math.pi * 440 * i / 44100)),) * 2)) for i in range(22050)))
w.close()
PY
echo "== audio (SDL_mixer, dummy device)"
SDL_AUDIODRIVER=dummy xvfb-run -a "$work/audio_backend" "$work/tone.wav"
echo "== window, keyboard and title (SDL under Xvfb, xdotool)"
xvfb-run -a -s "-screen 0 1024x768x24" "$here/run_window_input.sh" "$work/window_backend" "$work/window.out"
if [ -f "$rpg/assets/voicevox/core/lib/libvoicevox_core.so" ]; then
  "$cxx" $cflags -c "$rpg/mruby-rgss/src/tts.cxx" -o "$work/tts.o"
  "$cxx" $cflags -DRGSS_VOICEVOX_SOURCE_DIR="\"$rpg/assets/voicevox\"" -c "$rpg/src/voicevox_tts.cxx" -o "$work/voicevox_tts.o"
  "$cxx" $cflags -c "$here/tts_driver.cpp" -o "$work/tts_driver.o"
  "$cxx" "$work/tts_driver.o" "$work/tts.o" "$work/voicevox_tts.o" "$work/audio.o" "$work/sdl_audio.o" "$work/profiler.o" \
    "$work/log_bridge.o" "$work/mrbrt.o" $onig_lib $libs -o "$work/tts_backend"
  echo "== TTS (VOICEVOX CORE, Zundamon style 3)"
  SDL_AUDIODRIVER=dummy xvfb-run -a "$work/tts_backend"
else
  echo "== TTS skipped: VOICEVOX assets not present (run scripts/download/voicevox-zundamon.bash)"
fi
