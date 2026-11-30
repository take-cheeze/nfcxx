#!/usr/bin/env bash
# Layout dump: build a cpfe whose back end is be/nfcxx_layout.c (it prints the class layouts of the source: offsets,
# bases, the vtable pointer, sizes; scripts/nfcxx-layout-dump.rb runs it). The same approach as scripts/setup-libclang-edg.sh:
# 3rd/edg is not modified; build/layout-edg/tree links to it and replaces only the files below.
#   src/CMakeLists.txt             nfcxx_layout.c replaces the C++-generating back end (cp_gen_be.c's back_end is renamed)
#   cmake/macro-conf/nfcxx-layout/ EDG's C++ back-end configuration with the member-declaration lists kept and no IL
#                                  lowering (the same configuration the libclang back end uses; the front end still
#                                  lays out each class, which is what the dump reads).
# Result: build/layout-edg/cmake/bin/cpfe. LAYOUT_EDG_JOBS limits the parallel jobs.
set -euo pipefail
root=$(cd "$(dirname "$0")/.." && pwd)
src=${LAYOUT_EDG_SRC:-$root/3rd/edg}
out=${LAYOUT_EDG_OUT:-$root/build/layout-edg}
tree=$out/tree

if [ ! -f "$src/CMakeLists.txt" ]; then
  git -C "$root" submodule update --init --depth 1 3rd/edg
fi

rm -rf "$tree"; mkdir -p "$tree/src" "$tree/cmake/macro-conf/nfcxx-layout"  # keep $out/cmake: incremental rebuilds

link_all() { # link_all <from-dir> <to-dir> <exclude-name>...
  local from=$1 to=$2; shift 2
  for e in "$from"/* "$from"/.[!.]*; do
    [ -e "$e" ] || continue
    local n; n=$(basename "$e")
    for x in "$@"; do [ "$n" = "$x" ] && continue 2; done
    ln -s "$e" "$to/$n"
  done
}
link_all "$src" "$tree" src cmake
link_all "$src/src" "$tree/src" CMakeLists.txt
link_all "$src/cmake" "$tree/cmake" macro-conf
link_all "$src/cmake/macro-conf" "$tree/cmake/macro-conf" nfcxx-layout

# 1. Back end: nfcxx_layout.c joins the CORE list; cp_gen_be.c's back_end() is renamed so the C++ generator never runs.
sed 's/ cp_gen_be\.c / cp_gen_be.c nfcxx_layout.c /' "$src/src/CMakeLists.txt" > "$tree/src/CMakeLists.txt"
grep -q ' cp_gen_be.c nfcxx_layout.c ' "$tree/src/CMakeLists.txt" || { echo "setup-layout-edg: CORE list patch failed" >&2; exit 1; }
cp "$root/be/nfcxx_layout.c" "$tree/src/"
rm -f "$tree/src/cp_gen_be.c"  # a symlink into the submodule: write a copy, never through the link
sed 's/^void back_end(void)/void nfcxx_cp_gen_back_end_unused(void)/' "$src/src/cp_gen_be.c" > "$tree/src/cp_gen_be.c"
grep -q 'nfcxx_cp_gen_back_end_unused(void)' "$tree/src/cp_gen_be.c" || { echo "setup-layout-edg: cp_gen_be.c rename failed" >&2; exit 1; }
# folding.c calls mangled_typeinfo_string, declared only with IL lowering on (see setup-libclang-edg.sh).
rm -f "$tree/src/folding.c"
python3 - "$src/src/folding.c" "$tree/src/folding.c" <<'PY'
import sys
lines = open(sys.argv[1]).read().split('\n')
anchor = next(i for i, l in enumerate(lines) if 'Conditionally open the "edg" namespace' in l)
lines.insert(anchor, 'namespace edg { extern char *mangled_typeinfo_string(a_type *type); }  /* nfcxx: see setup-layout-edg.sh */')
open(sys.argv[2], 'w').write('\n'.join(lines))
PY

# 2. Macro config: the libclang-edg configuration (member lists kept, no IL lowering, Itanium ABI).
mkdir -p "$tree/cmake/macro-conf/nfcxx-layout"
cat > "$tree/cmake/macro-conf/nfcxx-layout/base.cmakedef" <<'CFG'
import <linux-gcc-release/base>
CFG
cat > "$tree/cmake/macro-conf/nfcxx-layout/cpfe.cmakedef" <<'CFG'
# Layout dump: the C++-generating back end's configuration; nfcxx_layout.c defines back_end() in its place.
import <linux-gcc-release/cpfe-cp>
MAINTAIN_CLASS_MEMBER_LIST=1
DO_IL_LOWERING=0
IA64_ABI=1
CFG
cat > "$tree/cmake/macro-conf/nfcxx-layout/cpfe-cp.cmakedef" <<'CFG'
import <linux-gcc-release/cpfe-cp>
CFG
cat > "$tree/cmake/macro-conf/nfcxx-layout/cdisp.cmakedef" <<'CFG'
import <linux-gcc-release/cdisp>
CFG

# 3. Base dir (predefined macros, EDG's own headers), as the other front-end builds do.
base=$out/edg-base
rm -rf "$base"; cp -r "$src/bases/docker/dev-env/gcc" "$base"
rm -rf "$base/include"; ln -s "$src/include_c++" "$base/include"

cd "$tree"
EDG_BASE=$base cmake -G Ninja -S "$tree" -B "$out/cmake" -DCMAKE_BUILD_TYPE=Release \
  -DEDG_MACRO_CONF=nfcxx-layout -DCMAKE_C_COMPILER=gcc -DCMAKE_CXX_COMPILER=g++ >"$out/configure.log" 2>&1 \
  || { tail -30 "$out/configure.log" >&2; exit 1; }
cd "$out/cmake"
ninja ${LAYOUT_EDG_JOBS:+-j$LAYOUT_EDG_JOBS} bin/cpfe >"$out/build.log" 2>&1 || { grep -m20 -B2 -A8 'error' "$out/build.log" >&2; exit 1; }
echo "layout cpfe built: $out/cmake/bin/cpfe (base dir: $base)"
