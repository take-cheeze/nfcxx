#!/usr/bin/env bash
# The first stage of the binding's mrustc build (docs/notes/mrbbc-mmtk.md, "mrustc"; monomir.sh is the build): every crate
# of the binding's tree (mmtk 0.33 and 81 others) is compiled by mrustc, its C by gcc, and the archive of those objects is
# printed. monomir.sh then puts each crate through the monomir route (Path B, QBE) in place of its gcc object. The C
# route through nfcc that this stage once was is dropped. The standard library is mrustc's (scripts/setup-mrustc.sh).
#   tools/mmtk-mrbbc/mrustc.sh
#   MRBBC_MMTK_CC=<cc>      the C compiler of mrustc's output (default: gcc)
#   MRBBC_MMTK_WORK=<dir>   the vendor tree, the crates and the archive (default: build/mmtk-mrustc)
# minicargo runs mrustc through mrustc/bin/mrustc, which answers `--version` as rustc does (for build scripts that parse it).
# Needs cargo once, for `cargo vendor` of Cargo.lock (crates.io). The vendored tree is patched:
#   - mmtk's build script is mrustc/mmtk-build.rs (its `built` and git2 build dependencies are dropped);
#   - mrustc/patches/*.patch, the forms mrustc 1.90 does not take yet (each patch says which).
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../.." && pwd)
mrustc=${MRUSTC:-$root/build/mrustc/src/bin/mrustc}
minicargo=${MINICARGO:-$root/build/mrustc/src/bin/minicargo}
std=${MRUSTC_STD:-$root/build/mrustc/src/output-1.90.0}
work=${MRBBC_MMTK_WORK:-$root/build/mmtk-mrustc}
cc=${MRBBC_MMTK_CC:-gcc}
out=$work/out
[ -x "$mrustc" ] && [ -f "$std/libstd.rlib.o" ] || { echo "mrustc.sh: no mrustc; run scripts/setup-mrustc.sh" >&2; exit 1; }
mkdir -p "$work"
export MRUSTC_TARGET_VER=1.90
# needs tools/mmtk-mrbbc/mrustc/compiler/lifetime-warn.patch in the mrustc build (see patches/README.md)
export MRUSTC_LIFETIME_WARN=1

# The vendored tree, patched once (a new Cargo.lock or patch needs `rm -rf build/mmtk-mrustc/vendor`).
if [ ! -d "$work/vendor" ]; then
  rm -rf "$work/vendor.tmp"
  (cd "$here/mrustc" && cargo vendor --locked -q "$work/vendor.tmp" > /dev/null)
  cp "$here/mrustc/mmtk-build.rs" "$work/vendor.tmp/mmtk/build.rs"
  ruby -e 'p = ARGV[0]; s = File.read(p); t = s.sub(/\[build-dependencies\.built\]\n(?:[a-z-]+ = .*\n)*/, "")
           abort "mrustc.sh: no built build-dependency in #{p}" if t == s
           File.write(p, t)' "$work/vendor.tmp/mmtk/Cargo.toml"
  for p in "$here"/mrustc/patches/*.patch; do patch -s -p1 -d "$work/vendor.tmp" < "$p"; done
  mv "$work/vendor.tmp" "$work/vendor"
fi

# The crates: minicargo finds the standard library in its output directory. CC is the compiler mrustc runs on its C.
[ -f "$out/libstd.rlib.o" ] || { mkdir -p "$out" && cp -r "$std/." "$out/"; }
(cd "$work" && MRUSTC=$mrustc MRUSTC_PATH=$here/mrustc/bin/mrustc CC=$cc "$minicargo" "$here/mrustc" --vendor-dir vendor --output-dir "$out" -j "$(nproc)" > minicargo.log 2>&1) ||
  { grep -B 12 'FAILING COMMAND' "$work/minicargo.log" | grep -v '^>' >&2 || tail -20 "$work/minicargo.log" >&2
    echo "mrustc.sh: minicargo failed ($work/minicargo.log)" >&2; exit 1; }
lib=$(ls "$out"/libmmtk_mrbbc-*.rlib | head -1)

# The glue: an executable's C, compiled without its main. mrustc's link command lists the crates' objects in order.
glue=$work/glue
mkdir -p "$glue"
# The executable's own link fails (the mrbbc_mmtk_scan_* callbacks are the runtime's); its C and command are kept.
rm -f "$glue/glue.c" "$glue/glue_cmd.txt"
CC=$cc "$mrustc" "$here/mrustc/glue.rs" -o "$glue/glue" -L "$out" --edition 2021 -O --extern "mmtk_mrbbc=$lib" \
  > "$glue/mrustc.log" 2>&1 || true
if [ ! -s "$glue/glue.c" ] || [ ! -s "$glue/glue_cmd.txt" ] || grep -qE ' error:[0-9]+:' "$glue/mrustc.log"; then
  tail -20 "$glue/mrustc.log" >&2; echo "mrustc.sh: the glue failed" >&2; exit 1
fi
"$cc" -c -O1 -Dmain=mmtk_mrbbc_glue_main -o "$glue/glue.o" "$glue/glue.c"
objs=$(tr -d '"' < "$glue/glue_cmd.txt" | tr ' ' '\n' | grep '\.rlib\.o$')
rm -f "$work/libmmtk_mrbbc.a"
# shellcheck disable=SC2086
ar rcs "$work/libmmtk_mrbbc.a" "$glue/glue.o" $objs
echo "$work/libmmtk_mrbbc.a"
