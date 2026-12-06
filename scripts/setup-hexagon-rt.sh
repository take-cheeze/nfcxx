#!/usr/bin/env bash
# Builds build/hexagon/rt.s: the Hexagon arithmetic helpers clang calls and a freestanding program has no library for
# (integer division and remainder, float and double division, square root), taken from LLVM's compiler-rt
# (compiler-rt/lib/builtins/hexagon, Apache-2.0 WITH LLVM-exception) at $llvm_rev, the llvmorg-18.1.3 tag.
# The C renderer's Hexagon programs (lib/uop, render_hexagon, docs/notes/uop-hexagon.md) are assembled in one unit with this
# file, because tests/hexagon/flatlink.rb links one object and no Hexagon linker exists here.
# Each source is preprocessed for -mv68 and its assembler macros are purged after it, so the next file can define them again.
# Needs git and a clang with the Hexagon target ($CLANG, default clang). Prints the path; exits 0 at once when it is built.
set -e
cd "$(dirname "$0")/.."
llvm_rev=c13b7485b87909fcf739f62cfa382b55407433c0
clang=${CLANG:-clang}
out=build/hexagon
files="divsi3 modsi3 udivsi3 umodsi3 divdi3 moddi3 udivdi3 umoddi3 sfdiv_opt dfdiv sfsqrt_opt dfsqrt"
mkdir -p $out
stamp=$out/rt-$llvm_rev-$(sha256sum "$0" | cut -c1-12)
if [ -f "$stamp" ] && [ -f $out/rt.s ]; then echo "$PWD/$out/rt.s"; exit 0; fi
src=$out/compiler-rt
rm -rf "$src"; mkdir -p "$src"
git -C "$src" init -q
git -C "$src" remote add origin https://github.com/llvm/llvm-project
git -C "$src" sparse-checkout set --no-cone compiler-rt/lib/builtins/hexagon >&2
git -C "$src" fetch -q --depth 1 --filter=blob:none origin $llvm_rev >&2
git -C "$src" checkout -q FETCH_HEAD >&2
[ "$(git -C "$src" rev-parse HEAD)" = "$llvm_rev" ] || { echo "fetch: got $(git -C "$src" rev-parse HEAD), wanted $llvm_rev" >&2; exit 1; }
tmp=$out/rt.s.tmp
echo "/* compiler-rt Hexagon builtins at $llvm_rev (Apache-2.0 WITH LLVM-exception), for -mv68: $files */" > $tmp
for f in $files; do
  "$clang" --target=hexagon-unknown-linux-musl -mv68 -E -P -x assembler-with-cpp "$src/compiler-rt/lib/builtins/hexagon/$f.S" -o $out/$f.s
  # dfsqrt.S types `sqrt` without defining it; the directive would leave an undefined symbol in every program
  grep -v '^ *\.type sqrt,' $out/$f.s >> $tmp
  grep -o '^ *\.macro [A-Za-z_0-9]*' $out/$f.s | awk '{print "\t.purgem " $2}' >> $tmp || true
  rm -f $out/$f.s
done
mv $tmp $out/rt.s
rm -f $out/rt-*; touch "$stamp"
echo "$PWD/$out/rt.s"
