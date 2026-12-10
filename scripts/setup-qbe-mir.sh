#!/usr/bin/env bash
# Build qbemir (tools/qbe-mir; docs/notes/qbe-mir.md): QBE IL compiled to machine code in memory by MIR, in process.
#   build/qbe-mir/libqbemir.a   the library (qbemir.h): QBE's parser, the translator, MIR and c2mir
#   build/qbe-mir/libqbemir.so  the same, exporting only qbemir_* (lib/eval dlopens it: NFCEVAL_JIT=qbemir)
#   build/qbe-mir/qbemir-run    runs IL (and C drivers through c2mir) in its own process
# MIR is the submodule 3rd/mir: the fork take-cheeze/mir, where each change to MIR is a branch on upstream
# (vnmakarov/mir):
#   code-hook       MIR_gen_set_code_hook: each function's code, frame and calls, for qbemir's unwind tables
#   code-relocs     MIR_gen_set_relocatable: code without folded addresses and its relocations (the code cache)
#   ra-gap-search   the register allocator in less time on long functions (the same code)
#   lazy-gen-lock   lazy generation one function at a time (threads)
# The submodule follows nfcxx, the branch merging them (.gitmodules). sljit (the submodule 3rd/sljit, upstream
# zherczeg/sljit) is the baseline tier's code generator (tools/qbe-mir/qbesljit.c, qbemir_sljit). QBE's parse.c,
# util.c and cfg.c come from 3rd/qbe as they are: parse-hooks.h turns parse.c's exit on an error into a return.
#
# Targets (docs/notes/qbe-mir.md, "Targets"): x86_64 and aarch64 Linux. The target is the compiler's (CC); a cross
# build names it with QBEMIR_ARCH, which picks ${QBEMIR_ARCH}-linux-gnu-gcc unless CC is set, and builds into
# build/qbe-mir-$QBEMIR_ARCH (the tests take the same QBEMIR_ARCH and run the programs under qemu-$QBEMIR_ARCH):
#   QBEMIR_ARCH=aarch64 scripts/setup-qbe-mir.sh      # build/qbe-mir-aarch64 (aarch64-linux-gnu-gcc)
# Each target has its own part of the translator and of the sljit tier (tools/qbe-mir/qbemir-ARCH.c,
# qbesljit-ARCH.c, included by qbemir.c and qbesljit.c) and its own MIR code generator (3rd/mir mir-gen-ARCH.c).
set -euo pipefail
root=$(cd "$(dirname "$0")/.." && pwd)
mir=$root/3rd/mir
sljit=$root/3rd/sljit/sljit_src
host=$(uname -m)
arch=${QBEMIR_ARCH:-}
if [ -n "$arch" ] && [ "$arch" != "$host" ]; then
  cc=${CC:-$arch-linux-gnu-gcc}
  out=$root/build/qbe-mir-$arch
else
  cc=${CC:-cc}
  arch=$($cc -dumpmachine | cut -d- -f1)
  out=$root/build/qbe-mir
  [ "$arch" = "$host" ] || out=$root/build/qbe-mir-$arch
fi
case $arch in
  x86_64) qbetgt=T_amd64_sysv ;;
  aarch64) qbetgt=T_arm64 ;;
  riscv64) qbetgt=T_rv64 ;;
  *) echo "setup-qbe-mir: no qbemir target for $arch" >&2; exit 2 ;;
esac
jobs=$(nproc 2>/dev/null || echo 4)

git -C "$root" submodule update --init 3rd/qbe 3rd/mir 3rd/sljit

rm -rf "$out"
mkdir -p "$out/o"
q=$root/3rd/qbe
t=$root/tools/qbe-mir
printf '#define Deftgt %s\n' "$qbetgt" > "$out/o/config.h"
mirflags=(-O3 -DNDEBUG -fPIC -g -std=gnu11 -fsigned-char -w)
qflags=(-O2 -fPIC -g -std=c99 -D_GNU_SOURCE -w -I"$out/o" -I"$q")
pids=()
"$cc" "${mirflags[@]}" -I"$mir" -c "$mir/mir.c" -o "$out/o/mir.o" & pids+=($!)
"$cc" "${mirflags[@]}" -I"$mir" -c "$mir/mir-gen.c" -o "$out/o/mir-gen.o" & pids+=($!)
"$cc" "${mirflags[@]}" -I"$mir" -I"$mir/c2mir" -c "$mir/c2mir/c2mir.c" -o "$out/o/c2mir.o" & pids+=($!)
"$cc" "${qflags[@]}" -include "$t/parse-hooks.h" -c "$q/parse.c" -o "$out/o/qbe-parse.o" & pids+=($!)
"$cc" "${qflags[@]}" -Ddie_=qbe_util_die_ -c "$q/util.c" -o "$out/o/qbe-util.o" & pids+=($!)
"$cc" "${qflags[@]}" -c "$q/cfg.c" -o "$out/o/qbe-cfg.o" & pids+=($!)
slflags=(-DSLJIT_CONFIG_AUTO=1 -DSLJIT_DEBUG=0 -DSLJIT_VERBOSE=0 -I"$sljit")
"$cc" -O2 -fPIC -g -std=gnu11 -w "${slflags[@]}" -c "$sljit/sljitLir.c" -o "$out/o/sljit.o" & pids+=($!)
"$cc" -O2 -fPIC -g -std=gnu11 -D_GNU_SOURCE -Wall -Wno-unused-parameter "${slflags[@]}" -I"$out/o" -I"$q" -I"$mir" -I"$t" \
  -c "$t/qbesljit.c" -o "$out/o/qbesljit.o" & pids+=($!)
# the code cache's files are for this build only: its key holds a hash of qbemir's and MIR's code generator sources
build=$(cat "$t"/qbemir*.[ch] "$t"/qbesljit*.[ch] "$mir"/mir.c "$mir"/mir.h "$mir"/mir-gen.c "$mir"/mir-gen.h \
  "$mir"/mir-gen-$arch.c "$mir"/mir-$arch.c | sha1sum | cut -c1-16)
"$cc" -O2 -fPIC -g -std=gnu11 -D_GNU_SOURCE -DQBEMIR_BUILD="\"$build\"" -Wall -Wno-unused-parameter -I"$out/o" -I"$q" -I"$mir" -I"$mir/c2mir" -I"$t" \
  -c "$t/qbemir.c" -o "$out/o/qbemir.o" & pids+=($!)
"$cc" -O2 -fPIC -g -std=gnu11 -D_GNU_SOURCE -Wall -c "$t/qbemir-elf.c" -o "$out/o/qbemir-elf.o" & pids+=($!)
"$cc" -O2 -g -Wall -I"$t" -c "$t/qbemir-run.c" -o "$out/o/qbemir-run.o" & pids+=($!)
# Path B's support library (be/nfcxx_ldrt.c: long double, __int128, __atomic_*_N, __builtin_cpu_*), which native Path B
# links take as libnfcxxld.a, as a shared object for `qbemir-run -l` (C++ from Path B in process)
"$cc" -O2 -fno-strict-aliasing -fPIC -shared -o "$out/libnfcxxld.so" "$root/be/nfcxx_ldrt.c" -lm & pids+=($!)
for p in "${pids[@]}"; do wait "$p"; done
ar rcs "$out/libqbemir.a" "$out"/o/{qbemir,qbemir-elf,qbesljit,sljit,qbe-parse,qbe-util,qbe-cfg,mir,mir-gen,c2mir}.o
# The same as a shared object that exports only qbemir_* (everything else is local, so a host's symbols cannot interpose on
# QBE's or MIR's): lib/eval dlopens it for its qbemir route (docs/notes/eval.md), so that hosts need not link MIR.
printf '{ global: qbemir_*; local: *; };\n' > "$out/o/libqbemir.map"
"$cc" -shared -o "$out/libqbemir.so" -Wl,--version-script="$out/o/libqbemir.map" \
  "$out"/o/{qbemir,qbemir-elf,qbesljit,sljit,qbe-parse,qbe-util,qbe-cfg,mir,mir-gen,c2mir}.o -ldl -lm -lpthread
"$cc" -rdynamic -o "$out/qbemir-run" "$out/o/qbemir-run.o" "$out/libqbemir.a" -ldl -lm -lpthread
echo "built ($arch): $out/qbemir-run, $out/libqbemir.a, $out/libqbemir.so, $out/libnfcxxld.so"
