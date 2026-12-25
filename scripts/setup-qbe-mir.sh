#!/usr/bin/env bash
# Build qbemir (tools/qbe-mir; docs/notes/qbe-mir.md): QBE IL compiled to machine code in memory by MIR, in process.
#   build/qbe-mir/libqbemir.a   the library (qbemir.h): the IL reader, the translators, MIR and c2mir
# (on macOS too, Apple silicon only: the shared libraries keep their .so names there)
#   build/qbe-mir/libqbemir.so  the same, exporting only qbemir_* (lib/eval dlopens it: NFCEVAL_JIT=qbemir)
#   build/qbe-mir/libqbe-as.so  tools/qbe-as, which qbemir loads for a unit's inline asm (x86-64, aarch64
#                               and riscv64; else and without it: cc)
#   build/qbe-mir/qbemir-run    runs IL (and C drivers through c2mir) in its own process
# MIR is the submodule 3rd/mir: the fork take-cheeze/mir, where each change to MIR is a branch on upstream
# (vnmakarov/mir):
#   code-hook       MIR_gen_set_code_hook: each function's code, frame and calls, for qbemir's unwind tables
#   code-relocs     MIR_gen_set_relocatable: code without folded addresses and its relocations (the code cache)
#   ra-gap-search   the register allocator in less time on long functions (the same code)
#   lazy-gen-lock   lazy generation one function at a time (threads)
#   code-hook-lines mark insns and their code offsets reported to the code hook (line numbers for gdb)
# The submodule follows nfcxx, the branch merging them (.gitmodules). sljit (the submodule 3rd/sljit, upstream
# zherczeg/sljit) is the baseline tier's code generator (tools/qbe-mir/qbesljit.c, qbemir_sljit). The IL reader
# is tools/qbe-mir/il-parse.c: nothing of 3rd/qbe is used.
# Targets (docs/notes/qbe-mir.md, "Targets"): the one of $CC (`$CC -dumpmachine`: x86_64, riscv64, ...), whose pieces
# are tools/qbe-mir/qbemir-<arch>.c and qbesljit-<arch>.c. A cross build goes to build/qbe-mir-<arch>:
#   CC=riscv64-linux-gnu-gcc scripts/setup-qbe-mir.sh    # build/qbe-mir-riscv64 (run it with qemu-riscv64)
set -euo pipefail
root=$(cd "$(dirname "$0")/.." && pwd)
mir=$root/3rd/mir
sljit=$root/3rd/sljit/sljit_src
cc=${CC:-cc}
machine=$("$cc" -dumpmachine)
arch=${machine%%-*}
host=$(uname -m)
obj=qbemir-elf   # the loader of inline asm's objects
case $machine in
*-apple-*)
  [ "$arch" = arm64 ] || { echo "setup-qbe-mir: no qbemir for macOS on $arch" >&2; exit 1; }
  arch=aarch64 obj=qbemir-macho
  [ "$host" != arm64 ] || host=aarch64 ;;
esac
if [ "$arch" = "$host" ]; then out=$root/build/qbe-mir; else out=$root/build/qbe-mir-$arch; fi
for f in qbemir qbesljit; do
  [ -f "$root/tools/qbe-mir/$f-$arch.c" ] || { echo "setup-qbe-mir: no qbemir for $arch (tools/qbe-mir/$f-$arch.c)" >&2; exit 1; }
done

git -C "$root" submodule update --init 3rd/mir 3rd/sljit

rm -rf "$out"
mkdir -p "$out/o"
t=$root/tools/qbe-mir
mirflags=(-O3 -DNDEBUG -fPIC -g -std=gnu11 -fsigned-char -w)
pids=()
"$cc" "${mirflags[@]}" -I"$mir" -c "$mir/mir.c" -o "$out/o/mir.o" & pids+=($!)
"$cc" "${mirflags[@]}" -I"$mir" -c "$mir/mir-gen.c" -o "$out/o/mir-gen.o" & pids+=($!)
"$cc" "${mirflags[@]}" -I"$mir" -I"$mir/c2mir" -c "$mir/c2mir/c2mir.c" -o "$out/o/c2mir.o" & pids+=($!)
"$cc" -O2 -fPIC -g -std=gnu11 -D_GNU_SOURCE -Wall -c "$t/il-parse.c" -o "$out/o/il-parse.o" & pids+=($!)
slflags=(-DSLJIT_CONFIG_AUTO=1 -DSLJIT_DEBUG=0 -DSLJIT_VERBOSE=0 -I"$sljit")
"$cc" -O2 -fPIC -g -std=gnu11 -w "${slflags[@]}" -c "$sljit/sljitLir.c" -o "$out/o/sljit.o" & pids+=($!)
"$cc" -O2 -fPIC -g -std=gnu11 -D_GNU_SOURCE -Wall -Wno-unused-parameter "${slflags[@]}" -I"$mir" \
  -c "$t/qbesljit.c" -o "$out/o/qbesljit.o" & pids+=($!)
"$cc" -O2 -fPIC -g -std=gnu11 -D_GNU_SOURCE -Wall -Wno-unused-parameter "${slflags[@]}" -I"$mir" \
  -c "$t/qbesljit-$arch.c" -o "$out/o/qbesljit-arch.o" & pids+=($!)
# the code cache's files are for this build only: its key holds a hash of qbemir's and MIR's code generator sources
build=$(cat "$t/il.h" "$t/il-parse.c" "$t/qbemir.c" "$t/qbemir-cache.c" "$t/qbemir-os.h" "$t/qbemir-asm.c" "$t/$obj.c" "$t/qbesljit.c" "$t/qbemir-$arch.c" "$t/qbesljit-$arch.c" \
  "$mir"/mir.c "$mir"/mir.h "$mir"/mir-gen.c "$mir"/mir-gen.h "$mir"/mir-gen-$arch.c "$mir"/mir-$arch.c | sha1sum | cut -c1-16)
"$cc" -O2 -fPIC -g -std=gnu11 -D_GNU_SOURCE -DQBEMIR_BUILD="\"$build\"" -Wall -Wno-unused-parameter -I"$mir" -I"$mir/c2mir" \
  -c "$t/qbemir.c" -o "$out/o/qbemir.o" & pids+=($!)
# x86-64's, aarch64's and riscv64's inline asm is assembled in process by tools/qbe-as, a shared object of its own that qbemir loads when
# it needs it (for another machine than this one, made with that machine's C++ compiler)
asflags=()
if [ "$arch" = x86_64 ] || [ "$arch" = aarch64 ] || [ "$arch" = riscv64 ]; then
  asflags=(-DQBEMIR_AS_LIB="\"$out/libqbe-as.so\"")
  (if [ "$arch" = "$host" ]; then
     ruby "$root/scripts/qbe-as.rb" --lib --quiet && cp "$root/build/qbe-as/libqbe-as.so" "$out/libqbe-as.so"
   else CXX=${CXX:-$arch-linux-gnu-g++} ruby "$root/scripts/qbe-as.rb" --lib --quiet --out="$out"; fi) \
    || echo "setup-qbe-mir: no libqbe-as.so: inline asm goes to cc" >&2 & pids+=($!)
fi
"$cc" -O2 -fPIC -g -std=gnu11 -D_GNU_SOURCE ${asflags[@]+"${asflags[@]}"} -Wall -c "$t/qbemir-asm.c" -o "$out/o/qbemir-asm.o" & pids+=($!)
"$cc" -O2 -fPIC -g -std=gnu11 -D_GNU_SOURCE -Wall -c "$t/$obj.c" -o "$out/o/qbemir-obj.o" & pids+=($!)
"$cc" -O2 -fPIC -g -std=gnu11 -D_GNU_SOURCE -Wall -Wno-unused-parameter -I"$mir" -I"$t" \
  -c "$t/qbemir-$arch.c" -o "$out/o/qbemir-arch.o" & pids+=($!)
"$cc" -O2 -g -Wall -I"$t" -c "$t/qbemir-run.c" -o "$out/o/qbemir-run.o" & pids+=($!)
# Path B's support library (be/nfcxx_ldrt.c: long double, __int128, __atomic_*_N, __builtin_cpu_*), which native Path B
# links take as libnfcxxld.a, as a shared object for `qbemir-run -l` (C++ from Path B in process)
"$cc" -O2 -fno-strict-aliasing -fPIC -shared -o "$out/libnfcxxld.so" "$root/be/nfcxx_ldrt.c" -lm & pids+=($!)
for p in "${pids[@]}"; do wait "$p"; done
ar rcs "$out/libqbemir.a" "$out"/o/{qbemir,qbemir-asm,qbemir-obj,qbemir-arch,qbesljit,qbesljit-arch,sljit,il-parse,mir,mir-gen,c2mir}.o
# The same as a shared object that exports only qbemir_* (everything else is local, so a host's symbols cannot interpose on
# the reader's or MIR's): lib/eval dlopens it for its qbemir route (docs/notes/eval.md), so that hosts need not link MIR.
if [ "$obj" = qbemir-macho ]; then
  echo '_qbemir_*' > "$out/o/libqbemir.map"
  export=-Wl,-exported_symbols_list,$out/o/libqbemir.map
else
  printf '{ global: qbemir_*; local: *; };\n' > "$out/o/libqbemir.map"
  export=-Wl,--version-script=$out/o/libqbemir.map
fi
"$cc" -shared -o "$out/libqbemir.so" "$export" \
  "$out"/o/{qbemir,qbemir-asm,qbemir-obj,qbemir-arch,qbesljit,qbesljit-arch,sljit,il-parse,mir,mir-gen,c2mir}.o -ldl -lm -lpthread
"$cc" -rdynamic -o "$out/qbemir-run" "$out/o/qbemir-run.o" "$out/libqbemir.a" -ldl -lm -lpthread
echo "built: $out/qbemir-run, $out/libqbemir.a, $out/libqbemir.so, $out/libnfcxxld.so"
