#!/usr/bin/env bash
# setup-edg-tidy.sh: build libedgtidy-fe.a (EDG front end supporting BOTH
# Tier 1 raw-lexer checks via cpp_driver() and Tier 2 semantic IL checks via
# back_end() in tools/edg-tidy/edg_tidy_bridge.cc).
# EDG_TIDY_PGO=1 also builds the edg-tidy binary, with profile-guided
# optimization: an instrumented build is trained on some of the tools' own
# sources and everything is built again with that profile.
# Uses the symlink-overlay pattern from setup-libclang-edg.rb; 3rd/edg is never modified.
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
SRC="${EDG_TIDY_SRC:-$ROOT/3rd/edg}"
OUT="${EDG_TIDY_OUT:-$ROOT/build/edg-tidy}"
TREE="$OUT/tree"

if [ ! -f "$SRC/CMakeLists.txt" ]; then
  git -C "$ROOT" submodule update --init --depth 1 3rd/edg
fi

rm -rf "$TREE"
mkdir -p "$TREE/src" "$TREE/src/edg-tidy-fe" "$TREE/cmake/macro-conf/nfcxx-tidy"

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
link_all "$SRC/src" "$TREE/src" CMakeLists.txt preproc.c cp_gen_be.c folding.c
link_all "$SRC/cmake" "$TREE/cmake" macro-conf
link_all "$SRC/cmake/macro-conf" "$TREE/cmake/macro-conf" nfcxx-tidy

# 1. Rename preproc.c's cpp_driver() so edg_tidy_bridge.cc provides Tier 1 raw-lexer cpp_driver().
sed 's/^void cpp_driver(void)/void edg_tidy_orig_cpp_driver_unused(void)/' \
  "$SRC/src/preproc.c" > "$TREE/src/preproc.c"
grep -q 'edg_tidy_orig_cpp_driver_unused(void)' "$TREE/src/preproc.c"

# 2. Rename cp_gen_be.c's back_end() so edg_tidy_bridge.cc provides Tier 2 semantic IL back_end().
sed 's/^void back_end(void)/void edg_tidy_cp_gen_back_end_unused(void)/' \
  "$SRC/src/cp_gen_be.c" > "$TREE/src/cp_gen_be.c"
grep -q 'edg_tidy_cp_gen_back_end_unused(void)' "$TREE/src/cp_gen_be.c"

# 3. Patch folding.c for mangled_typeinfo_string prototype (needed when DO_IL_LOWERING=0 && IA64_ABI=1).
python3 - "$SRC/src/folding.c" "$TREE/src/folding.c" <<'PY'
import sys
lines = open(sys.argv[1]).read().split('\n')
anchor = next(i for i, l in enumerate(lines) if 'Conditionally open the "edg" namespace' in l)
lines.insert(anchor, 'namespace edg { extern char *mangled_typeinfo_string(a_type *type); }  /* nfcxx: setup-edg-tidy.sh */')
open(sys.argv[2], 'w').write('\n'.join(lines))
PY

cp "$ROOT/tools/edg_utf8_column.h" "$TREE/src/"
cp "$ROOT/tools/edg-tidy/edg_tidy_bridge.cc" "$TREE/src/"
cp "$ROOT/tools/edg-tidy/edg_tidy_bridge.h" "$TREE/src/"
rm -rf "$TREE/src/ext" && mkdir -p "$TREE/src/ext" && cp "$ROOT"/tools/edg-tidy/ext/*.inc "$TREE/src/ext/"

cp "$SRC/src/CMakeLists.txt" "$TREE/src/CMakeLists.txt"
cat >> "$TREE/src/CMakeLists.txt" <<'EOF'

add_subdirectory(edg-tidy-fe)  # nfcxx: scripts/setup-edg-tidy.sh
EOF

cat > "$TREE/src/edg-tidy-fe/CMakeLists.txt" <<'EOF'
set(EDG_TIDY_FE_FILES ${CORE_FRONT_END_SOURCE_FILES} ${PROJECT_SOURCE_DIR}/edg_tidy_bridge.cc)
macro_configuration_to_compile_definitions("cpfe")
add_compile_definitions(EDG_MAIN=edg_tidy_edg_main)
set_source_files_properties(${EDG_TIDY_FE_FILES} PROPERTIES LANGUAGE CXX)
add_library(edgtidy-fe STATIC ${EDG_TIDY_FE_FILES})
add_dependencies(edgtidy-fe error-info)
set_target_properties(edgtidy-fe PROPERTIES ARCHIVE_OUTPUT_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR})
add_softfloat_to_target(edgtidy-fe)
EOF

cat > "$TREE/cmake/macro-conf/nfcxx-tidy/base.cmakedef" <<'EOF'
import <linux-gcc-release/base>
EOF
cat > "$TREE/cmake/macro-conf/nfcxx-tidy/cpfe.cmakedef" <<'EOF'
import <linux-gcc-release/cpfe-cp>
MAINTAIN_CLASS_MEMBER_LIST=1
DO_IL_LOWERING=0
IA64_ABI=1
RECORD_MACRO_INVOCATIONS=1
MACRO_INVOCATION_TREE_IN_IL=1
FULLY_RESOLVED_MACRO_POSITIONS=1
EOF
cat > "$TREE/cmake/macro-conf/nfcxx-tidy/cpfe-cp.cmakedef" <<'EOF'
import <linux-gcc-release/cpfe-cp>
EOF
cat > "$TREE/cmake/macro-conf/nfcxx-tidy/cdisp.cmakedef" <<'EOF'
import <linux-gcc-release/cdisp>
EOF

BASE="$OUT/edg-base"
rm -rf "$BASE"
cp -r "$SRC/bases/docker/dev-env/gcc" "$BASE"
rm -rf "$BASE/include"
ln -s "$SRC/include_c++" "$BASE/include"

# Configures and builds the front-end archive; $1: more compiler flags.
build_front_end() {
  (
    cd "$TREE"
    EDG_BASE="$BASE" cmake -G Ninja -S "$TREE" -B "$OUT/cmake" \
      -DCMAKE_BUILD_TYPE=Release \
      -DEDG_MACRO_CONF=nfcxx-tidy \
      -DCMAKE_C_COMPILER=gcc \
      -DCMAKE_CXX_COMPILER=g++ \
      -DCMAKE_CXX_FLAGS="$1" \
      > "$OUT/configure.log" 2>&1 || { tail -30 "$OUT/configure.log" >&2; exit 1; }
  )
  (
    cd "$OUT/cmake"
    ninja edgtidy-fe > "$OUT/build.log" 2>&1 || {
      grep -m20 -B2 -A8 'error' "$OUT/build.log" >&2 || tail -30 "$OUT/build.log" >&2
      exit 1
    }
  )
}

# The edg-tidy binary; $1: more compiler flags, $2: more to link.
build_tool() {
  make -C "$ROOT/tools/edg-tidy" -j"$(nproc)" EDG_OUT="$OUT" CXX="g++ -flto=auto $1" \
    EDG_TIDY_LDFLAGS="$2" > "$OUT/make.log" 2>&1 || { tail -30 "$OUT/make.log" >&2; exit 1; }
}

# What a PGO build makes under $OUT, and a later build must not reuse.
forget_build() {
  rm -rf -- "${OUT:?}/cmake" "${OUT:?}/obj"
  rm -f -- "${OUT:?}/edg-tidy"
}

if [ "${EDG_TIDY_PGO:-0}" != 1 ]; then
  build_front_end ""
else
  PROFILE="${OUT:?}/pgo-data"
  rm -rf -- "${PROFILE:?}"
  forget_build
  generate="-fprofile-generate=$PROFILE"
  build_front_end "$generate"
  # The front end runs in forked processes that leave with _exit(), which
  # would drop their counts.
  cat > "$OUT/pgo_exit.c" <<'EOF'
void __gcov_dump(void);
void __real__exit(int) __attribute__((noreturn));
void __wrap__exit(int status) {
  __gcov_dump();
  __real__exit(status);
}
EOF
  gcc -O2 -c "$OUT/pgo_exit.c" -o "$OUT/pgo_exit.o"
  build_tool "$generate" "-Wl,--wrap=_exit $OUT/pgo_exit.o"
  echo "edg-tidy: training the instrumented build"
  for f in fixes include_cleaner macros include_cycle; do
    # Findings make the exit status non-zero.
    "$OUT/edg-tidy" --semantic --checks='*,-clang-analyzer-*' "$ROOT/tools/edg-tidy/$f.cc" -- \
      -std=c++17 -I"$ROOT/tools/edg-tidy" -I"$ROOT/tools" > /dev/null 2>&1 || true
  done
  compgen -G "$PROFILE/*.gcda" > /dev/null || { echo "edg-tidy: training left no profile" >&2; exit 1; }
  forget_build
  # -fprofile-partial-training: what the training did not reach is still
  # optimized for speed, as without a profile.
  use="-fprofile-use=$PROFILE -fprofile-partial-training -Wno-missing-profile -Wno-coverage-mismatch"
  build_front_end "$use"
  build_tool "$use" ""
  echo "edg-tidy built with PGO: $OUT/edg-tidy"
fi

echo "edg-tidy front-end archive built: $OUT/cmake/src/edg-tidy-fe/libedgtidy-fe.a"
