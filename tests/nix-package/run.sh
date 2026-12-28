#!/usr/bin/env bash
# The flake's package and nfcxxStdenv (docs/notes/nix-package.md), built with "nfcxx nix": the pinned revisions, the package, a program (its
# output, its run-time dependencies, the same output from a second build) and the packages of nix/checks.nix with their tests.
# Needs a network the first time, and user namespaces. NFCXX_NIX_STORE: the store to use (default: the user's).
#   NIXPKGS=DIR   a nixpkgs tree in place of the locked one
#   CACHE=DIR     a binary cache in DIR (absolute), used and written: the front ends, the tools and the packages of nix/checks.nix, with what they
#                 refer to. A package that is there was built from the same compiler, sources and nixpkgs, and its tests passed.
#   NIX=COMMAND   another nix than "nfcxx nix" (2.18.1 and 2.34.6 pass); it uses /nix/store
#   CHECKS="..."  the packages of nix/checks.nix to build (default: all)
cd "$(dirname "$0")/../.."
root=$PWD fail=0
ok() { echo "ok   $1"; }
bad() { echo "FAIL $1"; [ -z "${2:-}" ] || tail -25 <<<"$2" | cut -c1-400; fail=1; }
ruby scripts/nix-pins.rb --check || fail=1
[ "${1:-}" != --pins ] || exit $fail
if [ -n "${NIX:-}" ]; then N=$NIX; export NIX_CONFIG="${NIX_CONFIG:-}"$'\n''extra-experimental-features = nix-command flakes'
else ./nfcxx nix --version > /dev/null || exit 1; N=$root/build/nfcnix; fi
tmp=$(mktemp -d); trap 'chmod -R u+w "$tmp"; rm -rf "$tmp"' EXIT   # (a store's files are read-only)
if [ -n "${NIXPKGS:-}" ]; then src="import $NIXPKGS { config = { }; overlays = [ (import $root/nix/overlay.nix) ]; }"
else src="(builtins.getFlake \"git+file://$root?shallow=1\").legacyPackages.\${builtins.currentSystem}"; fi
cat > "$tmp/t.nix" <<NIX
let pkgs = $src; in {
  inherit (pkgs) nfcxx;
  inherit (pkgs.nfcxx) stages;
  prog = import $root/tests/nix-package/prog.nix { inherit pkgs; };
  checks = import $root/nix/checks.nix pkgs;
}
NIX
# (a binary cache of what a change here seldom touches; everything else is in nixpkgs')
[ -z "${CACHE:-}" ] || export NIX_CONFIG="${NIX_CONFIG:-}"$'\n'"extra-substituters = file://$CACHE"$'\n''require-sigs = false'
build() { "$N" build --impure -f "$tmp/t.nix" "$@" 2>&1; }

out=$(build nfcxx -o "$tmp/nfcxx") && ok "the package" || { bad "the package" "$out"; exit 1; }
# the package's own "nfcxx nix", which finds its Ruby parts while another store hides the one that it is in
mkdir "$tmp/flake" && echo '{ outputs = { self }: { x = "flake ok"; }; }' > "$tmp/flake/flake.nix"
out=$("$N" shell --impure -f "$tmp/t.nix" nfcxx -c env NFCXX_NIX_STORE="$tmp/inner" nfcxx nix eval --raw "path:$tmp/flake#x" 2> "$tmp/err")
[ "$out" = "flake ok" ] && ok "the package's nfcxx nix" || bad "the package's nfcxx nix" "$out"$'\n'"$(cat "$tmp/err")"
out=$(build prog -o "$tmp/prog") && ok "a program" || bad "a program" "$out"
out=$("$N" shell --impure -f "$tmp/t.nix" prog -c x 2> "$tmp/err")
[ "$out" = $'n.cpp 3\n1 Jan  1 1980' ] && ok "its output" || bad "its output" "$out"$'\n'"$(cat "$tmp/err")"
out=$("$N" path-info -r "$tmp/prog" 2>&1)
if grep -qE -- '-nfcxx-(0|host|edg|pathb|tools)|gcc-[0-9.]+$|-dev$' <<<"$out"; then bad "its run-time dependencies: no compiler" "$out"; else ok "its run-time dependencies: no compiler"; fi
out=$(build prog --rebuild -o "$tmp/again") && ok "a second build gives the same" || bad "a second build gives the same" "$out"
checked=()
for p in ${CHECKS:-$("$N" eval --impure --raw -f "$tmp/t.nix" checks --apply 'c: toString (builtins.attrNames c)')}; do
  if out=$(build "checks.$p" -o "$tmp/$p"); then
    checked+=("checks.$p")
    if grep -q "^building '" <<<"$out"; then ok "$p, with its tests"; else ok "$p: there already, and nothing that it is built from has changed"; fi
  else
    bad "$p, with its tests" "$out"
    # what went wrong stands far from the end of a parallel build with warnings
    "$N" log --impure -f "$tmp/t.nix" "checks.$p" 2> /dev/null | grep -aE -B6 -A6 'error:|: Error |refused|FAILED|Failed|timed out|Killed|undefined reference' | head -80 | cut -c1-400
  fi
done
if [ -n "${CACHE:-}" ]; then
  rm -rf "$CACHE.new"
  kept=$("$N" path-info --impure -f "$tmp/t.nix" stages.frontEndC stages.frontEndPathB stages.tools stages.cudaTool "${checked[@]}") &&
    out=$("$N" copy --to "file://$CACHE.new?compression=zstd" $kept 2>&1) && rm -rf "$CACHE" && mv "$CACHE.new" "$CACHE" &&
    ok "the compiler's parts and the packages, in the cache" || bad "the compiler's parts and the packages, in the cache" "$out"
fi
exit $fail
