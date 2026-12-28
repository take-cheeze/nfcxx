#!/usr/bin/env bash
# What a change in this repository builds again in Nix (docs/notes/nix-package.md, "Caching"): the derivations before and after an edit of one
# file. Nothing is built.
#   NIX=COMMAND, NIXPKGS=DIR   as for run.sh
cd "$(dirname "$0")/../.." || exit 1
root=$PWD fail=0
if [ -n "${NIX:-}" ]; then N=$NIX; export NIX_CONFIG="${NIX_CONFIG:-}"$'\n''extra-experimental-features = nix-command flakes'
else ./nfcxx nix --version > /dev/null || exit 1; N=$root/build/nfcnix; fi
tmp=$(mktemp -d); trap 'rm -rf "$tmp"' EXIT
if [ -n "${NIXPKGS:-}" ]; then nixpkgs=$NIXPKGS
else nixpkgs="(builtins.getFlake \"git+file://$root?shallow=1\").inputs.nixpkgs"; fi
mkdir "$tmp/tree"
cp -r --parents nfcxx nfcc LICENSE be lib scripts nix tools/{cuda-rewrite,nix,pathb-cg,qbe-as,weak-symbols} "$tmp/tree"
# derivations NAME: the hash of each part's derivation, one a line
derivations() {
  "$N" eval --impure --raw --expr "let pkgs = import $nixpkgs { system = \"x86_64-linux\"; config = { }; overlays = [ (import $tmp/tree/nix/overlay.nix) ]; };
    s = pkgs.nfcxx.stages; in builtins.concatStringsSep \"\" (map (p: \"\${p.n} \${builtins.unsafeDiscardStringContext p.d.drvPath}\\n\") [
    { n = \"edg\"; d = s.frontEndC; } { n = \"pathb\"; d = s.frontEndPathB; } { n = \"tools\"; d = s.tools; } { n = \"cuda\"; d = s.cudaTool; } { n = \"nix\"; d = s.nixTool; } { n = \"nfcxx\"; d = pkgs.nfcxx; }
    { n = \"packages\"; d = pkgs.pugixml.override { stdenv = pkgs.nfcxxStdenv; }; } ])" 2> "$tmp/err" > "$1" || { cat "$tmp/err"; exit 1; }
}
derivations "$tmp/before"
# changes FILE PARTS...: an edit of FILE changes these and no others
changes() {
  local file=$1 have; shift
  cp "$tmp/tree/$file" "$tmp/saved" || { fail=1; return; }
  echo "# edited" >> "$tmp/tree/$file"
  derivations "$tmp/after"; cp "$tmp/saved" "$tmp/tree/$file"
  have=$(diff "$tmp/before" "$tmp/after" | sed -n 's/^> \([a-z]*\) .*/\1/p' | tr '\n' ' ')
  if [ "$have" = "${*:+$* }" ]; then echo "ok   $file: ${*:-nothing}"; else echo "FAIL $file: builds $have, not ${*:-nothing}"; fail=1; fi
}
changes scripts/pathb-ssa.rb nfcxx packages
changes scripts/monomir-to-pathb.rb nfcxx
changes scripts/nfcxx-nix.rb nfcxx
changes tools/nix/main.cpp nix nfcxx
changes scripts/setup-curl.rb nix nfcxx
changes lib/uop/nfcuop.cpp nfcxx
changes scripts/uopgen/decide.rb nfcxx
changes tools/cuda-rewrite/tables.inc cuda nfcxx
changes tools/pathb-cg/a64-emit.cpp tools nfcxx packages
changes be/nfcxx_ir.c pathb nfcxx packages
changes scripts/setup-edg.sh edg nfcxx packages
exit $fail
