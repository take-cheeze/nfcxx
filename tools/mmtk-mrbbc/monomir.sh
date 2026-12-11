#!/usr/bin/env bash
# Builds the MMTk binding of the mrbbc runtime through nfcxx's monomir route (docs/notes/mrustc-monomir.md) and prints
# the archive to link. mrustc.sh builds the crates first (their C by gcc, MRBBC_MMTK_CC), and mrustc/bin/mrustc keeps each
# library crate's arguments. Each crate the archive links is then compiled again with -C codegen-type=monomir, and its
# dump goes through scripts/monomir-lib.sh (monomir-to-pathb.rb --lib, the SSA route, QBE), which takes the linkage of
# each definition from the crate's gcc object. The archive has the monomir object of each crate that translates whole
# and the gcc object of the others (listed on stderr). The standard library and the glue (the allocator shim and the
# panic handler, mrustc/glue.rs) stay gcc-built.
#   tools/mmtk-mrbbc/monomir.sh
#   MRBBC_MMTK_WORK=<dir>   the crates and the archive (default: build/mmtk-monomir)
#   MRBBC_MMTK_GCC=<list>   crates (output names, e.g. libmmtk-0_33_0) kept gcc-built, space-separated
# The vendored tree is copied from build/mmtk-mrustc when that has one (mrustc.sh makes it otherwise).
# Status of each crate in <work>/mir/<crate>.status: monomir, gcc (the monomir route failed; why is in <crate>.log).
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../.." && pwd)
mrustc=${MRUSTC:-$root/build/mrustc/src/bin/mrustc}
work=${MRBBC_MMTK_WORK:-$root/build/mmtk-monomir}
export MRUSTC_TARGET_VER=1.90 MRUSTC_LIFETIME_WARN=1
mkdir -p "$work/args" "$work/mir"
[ -d "$work/vendor" ] || [ ! -d "$root/build/mmtk-mrustc/vendor" ] || cp -r "$root/build/mmtk-mrustc/vendor" "$work/vendor"
MRBBC_MMTK_WORK=$work MRBBC_MMTK_CC=${MRBBC_MMTK_CC:-gcc} MRBBC_MMTK_ARGS=$work/args "$here/mrustc.sh" > /dev/null

# A crate's monomir dump, <work>/mir/<crate>.mir: mrustc again with the crate's arguments ($1 is its gcc object).
dump() {
  local obj=$1 name m args=() envs=() a skip="" margs=()
  name=$(basename "$obj" .o)
  m=$work/mir/$name
  rm -f "$m.status" "$m.mir"
  mapfile -d '' args < "$work/args/$name.args"
  [ -f "$work/args/$name.env" ] && mapfile -d '' envs < "$work/args/$name.env"
  for a in "${args[@]}"; do
    if [ "$skip" = o ]; then margs+=("$m"); skip=""; continue; fi
    if [ "$skip" = C ]; then skip=""; case $a in emit-depfile=*) unset 'margs[-1]'; continue ;; esac; fi
    case $a in -o) skip=o ;; -C) skip=C ;; esac
    margs+=("$a")
  done
  (cd "$work" && env ${envs[@]+"${envs[@]}"} "$mrustc" "${margs[@]}" -C codegen-type=monomir) > "$m.log" 2>&1 || true
}
# Its translation, once every dump is written (a crate reads the type of another crate's static from that one's dump):
# <work>/mir/<crate>.o and .status.
translate() {
  local obj=$1 name m
  name=$(basename "$obj" .o)
  m=$work/mir/$name
  case " ${MRBBC_MMTK_GCC:-} " in *" ${name%.rlib} "*) echo gcc > "$m.status"; return 0 ;; esac
  if [ -s "$m.mir" ] && "$root/scripts/monomir-lib.sh" "$m.mir" -o "$m.o" --linkage "$obj" >> "$m.log" 2>&1; then
    echo monomir > "$m.status"
  else
    echo gcc > "$m.status"
  fi
}
export -f dump translate
export work mrustc root
export MONOMIR_MIR_PATH=$work/mir

# The crates the glue's link lists, less the standard library's (they have no recorded arguments).
objs=$(tr -d '"' < "$work/glue/glue_cmd.txt" | tr ' ' '\n' | grep '\.rlib\.o$')
crates=()
for o in $objs; do [ -f "$work/args/$(basename "$o" .o).args" ] && crates+=("$o"); done
printf '%s\0' "${crates[@]}" | xargs -0 -n 1 -P "$(nproc)" bash -c 'dump "$1"' _
printf '%s\0' "${crates[@]}" | xargs -0 -n 1 -P "$(nproc)" bash -c 'translate "$1"' _

members=("$work/glue/glue.o") n=0 gccs=()
for o in $objs; do
  m=$work/mir/$(basename "$o" .o)
  if [ -f "$m.status" ] && [ "$(cat "$m.status")" = monomir ]; then
    members+=("$m.o"); n=$((n + 1))
  else
    members+=("$o"); [ -f "$m.status" ] && gccs+=("$(basename "$o" .rlib.o)")
  fi
done
echo "monomir.sh: ${n} of ${#crates[@]} crates through the monomir route; gcc: ${gccs[*]:-none}" >&2
rm -f "$work/libmmtk_mrbbc-monomir.a"
ar rcs "$work/libmmtk_mrbbc-monomir.a" "${members[@]}"
echo "$work/libmmtk_mrbbc-monomir.a"
