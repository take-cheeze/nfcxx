#!/usr/bin/env bash
# Native mrbbc script world: scripts/nfcxx-early-exit.rb, unchanged, compiled as the driver's helper (build/mrbbc-scripts/
# nfcxx-early-exit, HELPER_LIST of the driver) and checked against the Ruby script case by case: stdout, stderr and status. The cases
# are pre or post (or a bad command) with a state record file on stdin; the EDG check sees an executable eccp, a missing one, one
# that is not executable and a directory. tests/driver-early-exit covers the driver itself.
set -euo pipefail
cd "$(dirname "$0")/../.."
root=$PWD
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
ruby_bin=${BC2CPP_RUBY:-ruby}
mkdir -p "$work/edg" "$work/edg-plain" "$work/edg-dir/eccp"
printf '#!/bin/sh\nexit 0\n' > "$work/edg/eccp" && chmod +x "$work/edg/eccp"
printf '#!/bin/sh\nexit 0\n' > "$work/edg-plain/eccp" && chmod -x "$work/edg-plain/eccp"
# a state record file: each "NAME=VALUE" is one NUL-terminated record "sNAME=VALUE" (nfcxx-body.rb, early_records)
state() { local f=$1; shift; : > "$f"; for kv in "$@"; do printf 's%s\0' "$kv" >> "$f"; done; }
base=(nobj=0 cfiles_n=0 cu_n=0 stdin_src=0 emit_hip=0 compile_only=1 emit_c=0 xlang= depmode= dialect=g++)
state "$work/ok.rec" ncpp=1 "${base[@]}" "edg=$work/edg"
state "$work/none.rec" ncpp=0 "${base[@]}" "edg=$work/edg"
state "$work/obj-only.rec" ncpp=0 "${base[@]}" nobj=2 "edg=$work/edg"
state "$work/cfile-only.rec" ncpp=0 "${base[@]}" cfiles_n=1 "edg=/nonexistent"
state "$work/hip.rec" ncpp=0 "${base[@]}" cu_n=1 emit_hip=1 "edg=$work/edg"
state "$work/hip-two.rec" ncpp=0 "${base[@]}" cu_n=2 emit_hip=1 "edg=$work/edg"
state "$work/hip-zero.rec" ncpp=1 "${base[@]}" cu_n=0 emit_hip=1 "edg=$work/edg"
state "$work/stdin.rec" ncpp=0 "${base[@]}" stdin_src=1 "edg=$work/edg"
state "$work/xlang-c.rec" ncpp=1 "${base[@]}" xlang=c "edg=$work/edg"
state "$work/xlang-none.rec" ncpp=1 "${base[@]}" xlang=none "edg=$work/edg"
state "$work/xlang-cxx.rec" ncpp=1 "${base[@]}" xlang=c++ "edg=$work/edg"
state "$work/xlang-odd.rec" ncpp=1 "${base[@]}" "xlang=c++-header x=y" "edg=$work/edg"
state "$work/depmode.rec" ncpp=1 "${base[@]}" compile_only=0 depmode=-MD "edg=$work/edg"
state "$work/depmode-c.rec" ncpp=1 "${base[@]}" depmode=-MMD "edg=$work/edg"
state "$work/edg-missing.rec" ncpp=1 "${base[@]}" edg=/nonexistent
state "$work/edg-empty.rec" ncpp=1 "${base[@]}" edg=
state "$work/edg-plain.rec" ncpp=1 "${base[@]}" "edg=$work/edg-plain"
state "$work/edg-dir.rec" ncpp=1 "${base[@]}" "edg=$work/edg-dir"
state "$work/emit-c.rec" ncpp=0 "${base[@]}" nobj=0 cfiles_n=1 emit_c=1 edg=/nonexistent
state "$work/obj-link.rec" ncpp=0 "${base[@]}" nobj=1 edg=/nonexistent
state "$work/dialect.rec" ncpp=1 "${base[@]}" dialect=bogus "edg=$work/edg"
state "$work/clang.rec" ncpp=1 "${base[@]}" dialect=clang "edg=$work/edg"
state "$work/no-dialect.rec" ncpp=1 nobj=0 "edg=$work/edg"
printf 'xignored\0sncpp=1\0sdialect=g++\0s\0sedg=%s\0' "$work/edg" > "$work/odd.rec"
: > "$work/empty.rec"

cases="$work/cases.txt"
{
  for rec in ok none obj-only cfile-only hip hip-two hip-zero stdin empty; do echo "<$work/$rec.rec pre"; done
  for rec in ok stdin xlang-c xlang-none xlang-cxx xlang-odd depmode depmode-c edg-missing edg-empty edg-plain edg-dir emit-c \
             obj-link dialect clang no-dialect odd empty; do
    echo "<$work/$rec.rec post"
  done
  echo "<$work/ok.rec bogus"
  echo "<$work/ok.rec"
  echo "<$work/ok.rec post extra"
} > "$cases"

"$ruby_bin" bc2cpp/tools/script_world/compiled_run.rb --backend mrbbc \
  --script scripts/nfcxx-early-exit.rb --tail 'exit 0\n' --entry 'exit 0' --cases "$cases" \
  --bench "<$work/ok.rec post" --repeat "${PATHB_BENCH_REPEAT:-3}" --chdir "$root"
echo 'PASS mrbbc nfcxx_early_exit_mrbbc'
