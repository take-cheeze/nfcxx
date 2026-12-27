#!/usr/bin/env bash
# setup-edg-format.sh: build libedgformat-fe.a (EDG front end with our raw-lexer
# cpp_driver in tools/edg-format/edg_lex_bridge.cc) using the view-of-the-submodule
# pattern from scripts/setup-libclang-edg.rb. 3rd/edg is never modified.
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
SRC="${EDG_FORMAT_SRC:-$ROOT/3rd/edg}"
OUT="${EDG_FORMAT_OUT:-$ROOT/build/edg-format}"
TREE="$OUT/tree"

if [ ! -f "$SRC/CMakeLists.txt" ]; then
  git -C "$ROOT" submodule update --init --depth 1 3rd/edg
fi

rm -rf "$TREE"
mkdir -p "$TREE/src" "$TREE/src/edg-format-fe" "$TREE/cmake/macro-conf/nfcxx-format"

link_all() {
  local from="$1" to="$2"; shift 2
  local excl=" $* "
  for e in "$from"/* "$from"/.[!.]*; do
    [ -e "$e" ] || continue
    local n
    n="$(basename "$e")"
    case "$excl" in *" $n "*) continue ;; esac
    ln -s "$e" "$to/$n"
  done
}

link_all "$SRC" "$TREE" src cmake
link_all "$SRC/src" "$TREE/src" CMakeLists.txt preproc.c
link_all "$SRC/cmake" "$TREE/cmake" macro-conf
link_all "$SRC/cmake/macro-conf" "$TREE/cmake/macro-conf" nfcxx-format

# Rename preproc.c's cpp_driver() so edg_lex_bridge.cc provides our raw-lexer cpp_driver().
sed 's/^void cpp_driver(void)/void edg_orig_cpp_driver_unused(void)/' \
  "$SRC/src/preproc.c" > "$TREE/src/preproc.c"
grep -q 'edg_orig_cpp_driver_unused(void)' "$TREE/src/preproc.c"

cp "$ROOT/tools/edg_utf8_column.h" "$TREE/src/"
cp "$ROOT/tools/edg-format/edg_lex_bridge.cc" "$TREE/src/"
cp "$ROOT/tools/edg-format/edg_lex_bridge.h" "$TREE/src/"

cp "$SRC/src/CMakeLists.txt" "$TREE/src/CMakeLists.txt"
cat >> "$TREE/src/CMakeLists.txt" <<'EOF'

add_subdirectory(edg-format-fe)  # nfcxx: scripts/setup-edg-format.sh
EOF

cat > "$TREE/src/edg-format-fe/CMakeLists.txt" <<'EOF'
set(EDG_FORMAT_FE_FILES ${CORE_FRONT_END_SOURCE_FILES} ${PROJECT_SOURCE_DIR}/edg_lex_bridge.cc)
macro_configuration_to_compile_definitions("cpfe")
add_compile_definitions(EDG_MAIN=edg_format_edg_main)
set_source_files_properties(${EDG_FORMAT_FE_FILES} PROPERTIES LANGUAGE CXX)
add_library(edgformat-fe STATIC ${EDG_FORMAT_FE_FILES})
add_dependencies(edgformat-fe error-info)
set_target_properties(edgformat-fe PROPERTIES ARCHIVE_OUTPUT_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR})
add_softfloat_to_target(edgformat-fe)
EOF

cat > "$TREE/cmake/macro-conf/nfcxx-format/base.cmakedef" <<'EOF'
import <linux-gcc-release/base>
EOF
cat > "$TREE/cmake/macro-conf/nfcxx-format/cpfe.cmakedef" <<'EOF'
import <linux-gcc-release/cpfe>
EOF
cat > "$TREE/cmake/macro-conf/nfcxx-format/cpfe-cp.cmakedef" <<'EOF'
import <linux-gcc-release/cpfe-cp>
EOF
cat > "$TREE/cmake/macro-conf/nfcxx-format/cdisp.cmakedef" <<'EOF'
import <linux-gcc-release/cdisp>
EOF

BASE="$OUT/edg-base"
rm -rf "$BASE"
cp -r "$SRC/bases/docker/dev-env/gcc" "$BASE"
rm -rf "$BASE/include"
ln -s "$SRC/include_c++" "$BASE/include"

(
  cd "$TREE"
  EDG_BASE="$BASE" cmake -G Ninja -S "$TREE" -B "$OUT/cmake" \
    -DCMAKE_BUILD_TYPE=Release \
    -DEDG_MACRO_CONF=nfcxx-format \
    -DCMAKE_C_COMPILER=gcc \
    -DCMAKE_CXX_COMPILER=g++ \
    > "$OUT/configure.log" 2>&1 || { tail -30 "$OUT/configure.log" >&2; exit 1; }
)

(
  cd "$OUT/cmake"
  ninja edgformat-fe > "$OUT/build.log" 2>&1 || {
    grep -m20 -B2 -A8 'error' "$OUT/build.log" >&2 || tail -30 "$OUT/build.log" >&2
    exit 1
  }
)

echo "edg-format front-end archive built: $OUT/cmake/src/edg-format-fe/libedgformat-fe.a"
