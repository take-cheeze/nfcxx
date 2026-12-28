#!/usr/bin/env bash
# setup-edg-tidy.sh: build libedgtidy-fe.a (EDG front end supporting BOTH
# Tier 1 raw-lexer checks via cpp_driver() and Tier 2 semantic IL checks via
# back_end() in tools/edg-tidy/edg_tidy_bridge.cc).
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
link_all "$SRC/src" "$TREE/src" CMakeLists.txt preproc.c cp_gen_be.c folding.c interpret.c scope_stk.c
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

# 4. Fix an EDG interpreter crash: when the constexpr stack grows by a new
#    block, alloc_constexpr_stack_block() also empties the list of pending
#    destructions (and of large blocks), and process_ctor_work() then walks off
#    the end of it.  Seen with a static std::unordered_set<std::string> of about
#    a hundred elements in C++20.
python3 - "$SRC/src/interpret.c" "$TREE/src/interpret.c" <<'PY'
import sys
text = open(sys.argv[1], encoding='latin-1', newline='').read()
call = """    /* The current block is the last block: Allocate a new one. */
    alloc_constexpr_stack_block(sss);
"""
kept = """    /* The current block is the last block: Allocate a new one. */
    a_byte *large_blocks = sss->large_blocks;  /* nfcxx: setup-edg-tidy.sh */
    a_constexpr_destruction *destructions = sss->destructions;
    alloc_constexpr_stack_block(sss);
    sss->large_blocks = large_blocks;
    sss->destructions = destructions;
"""
if text.count(call) != 1:
    sys.exit('setup-edg-tidy.sh: interpret.c no longer matches the stack block patch')
open(sys.argv[2], 'w', encoding='latin-1', newline='').write(text.replace(call, kept))
PY

# 5. Fix an EDG front-end loop (as scripts/setup-pathb.sh does).  A generic
#    lambda under a block-scope `using namespace` is instantiated with the
#    block's scopes entered again, and a using-directive entry then stays at a
#    scope off the lookup chain: names are not found, and the list of such
#    entries becomes cyclic, so a later lookup never ends.
python3 - "$SRC/src/scope_stk.c" "$TREE/src/scope_stk.c" <<'PY'
import sys
text = open(sys.argv[1], encoding='latin-1', newline='').read()
old = """      if (set_value) {
        new_depth = audp->scope_depth_at_which_using_directive_applies;
"""
new = """      if (set_value) {
        new_depth = determine_scope_at_which_using_directive_applies(  /* nfcxx: setup-edg-tidy.sh */
                                                          nssp->symbol, ssep);
        audp->scope_depth_at_which_using_directive_applies = new_depth;
"""
if text.count(old) != 1:
    sys.exit('setup-edg-tidy.sh: scope_stk.c no longer matches the using-directive patch')
open(sys.argv[2], 'w', encoding='latin-1', newline='').write(text.replace(old, new))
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

(
  cd "$TREE"
  EDG_BASE="$BASE" cmake -G Ninja -S "$TREE" -B "$OUT/cmake" \
    -DCMAKE_BUILD_TYPE=Release \
    -DEDG_MACRO_CONF=nfcxx-tidy \
    -DCMAKE_C_COMPILER=gcc \
    -DCMAKE_CXX_COMPILER=g++ \
    > "$OUT/configure.log" 2>&1 || { tail -30 "$OUT/configure.log" >&2; exit 1; }
)

(
  cd "$OUT/cmake"
  ninja edgtidy-fe > "$OUT/build.log" 2>&1 || {
    grep -m20 -B2 -A8 'error' "$OUT/build.log" >&2 || tail -30 "$OUT/build.log" >&2
    exit 1
  }
)

echo "edg-tidy front-end archive built: $OUT/cmake/src/edg-tidy-fe/libedgtidy-fe.a"
