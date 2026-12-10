#!/usr/bin/env bash
# Build qbemir (tools/qbe-mir; docs/notes/qbe-mir.md): QBE IL compiled to machine code in memory by MIR, in process.
#   build/qbe-mir/libqbemir.a   the library (qbemir.h): QBE's parser, the translator, MIR and c2mir
#   build/qbe-mir/qbemir-run    runs IL (and C drivers through c2mir) in its own process
# MIR is fetched at the pinned commit below into build/mir-src (network access to github.com, once), from the fork
# take-cheeze/mir, where each change to MIR is a branch on upstream (vnmakarov/mir):
#   code-hook   MIR_gen_set_code_hook: each function's code, frame and calls, for qbemir's unwind tables
# The pin is the tip of the branch qbemir needs (with several, a branch merging them). QBE's parse.c, util.c and cfg.c
# come from 3rd/qbe, unchanged: parse-hooks.h turns parse.c's exit on an error into a return.
set -euo pipefail
root=$(cd "$(dirname "$0")/.." && pwd)
mir_repo=https://github.com/take-cheeze/mir.git
mir_pin=ccaf16b660af31da584780af006cd448971b8a2d   # code-hook, on vnmakarov/mir master of 2026-12-02 (b1360f38)
mir=$root/build/mir-src
out=$root/build/qbe-mir
cc=${CC:-cc}
jobs=$(nproc 2>/dev/null || echo 4)

git -C "$root" submodule update --init 3rd/qbe
if [ "$(git -C "$mir" rev-parse HEAD 2>/dev/null || true)" != "$mir_pin" ]; then
  rm -rf "$mir"
  mkdir -p "$mir"
  git -C "$mir" init -q
  git -C "$mir" fetch -q --depth 1 "$mir_repo" "$mir_pin"
  git -C "$mir" checkout -q FETCH_HEAD
fi

rm -rf "$out"
mkdir -p "$out/o"
q=$root/3rd/qbe
t=$root/tools/qbe-mir
printf '#define Deftgt T_amd64_sysv\n' > "$out/o/config.h"
mirflags=(-O3 -DNDEBUG -fPIC -g -std=gnu11 -fsigned-char -w)
qflags=(-O2 -fPIC -g -std=c99 -D_GNU_SOURCE -w -I"$out/o" -I"$q")
pids=()
"$cc" "${mirflags[@]}" -I"$mir" -c "$mir/mir.c" -o "$out/o/mir.o" & pids+=($!)
"$cc" "${mirflags[@]}" -I"$mir" -c "$mir/mir-gen.c" -o "$out/o/mir-gen.o" & pids+=($!)
"$cc" "${mirflags[@]}" -I"$mir" -I"$mir/c2mir" -c "$mir/c2mir/c2mir.c" -o "$out/o/c2mir.o" & pids+=($!)
"$cc" "${qflags[@]}" -include "$t/parse-hooks.h" -c "$q/parse.c" -o "$out/o/qbe-parse.o" & pids+=($!)
"$cc" "${qflags[@]}" -Ddie_=qbe_util_die_ -c "$q/util.c" -o "$out/o/qbe-util.o" & pids+=($!)
"$cc" "${qflags[@]}" -c "$q/cfg.c" -o "$out/o/qbe-cfg.o" & pids+=($!)
"$cc" -O2 -fPIC -g -std=gnu11 -D_GNU_SOURCE -Wall -Wno-unused-parameter -I"$out/o" -I"$q" -I"$mir" -I"$mir/c2mir" \
  -c "$t/qbemir.c" -o "$out/o/qbemir.o" & pids+=($!)
"$cc" -O2 -g -Wall -I"$t" -c "$t/qbemir-run.c" -o "$out/o/qbemir-run.o" & pids+=($!)
# Path B's support library (be/nfcxx_ldrt.c: long double, __int128, __atomic_*_N, __builtin_cpu_*), which native Path B
# links take as libnfcxxld.a, as a shared object for `qbemir-run -l` (C++ from Path B in process)
"$cc" -O2 -fno-strict-aliasing -fPIC -shared -o "$out/libnfcxxld.so" "$root/be/nfcxx_ldrt.c" -lm & pids+=($!)
for p in "${pids[@]}"; do wait "$p"; done
ar rcs "$out/libqbemir.a" "$out"/o/{qbemir,qbe-parse,qbe-util,qbe-cfg,mir,mir-gen,c2mir}.o
"$cc" -rdynamic -o "$out/qbemir-run" "$out/o/qbemir-run.o" "$out/libqbemir.a" -ldl -lm -lpthread
echo "built: $out/qbemir-run, $out/libqbemir.a, $out/libnfcxxld.so"
