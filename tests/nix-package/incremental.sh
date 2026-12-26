#!/usr/bin/env bash
# nfcxxIncremental (docs/notes/nix-incremental.md), built with "nfcxx nix": the same program as without it, and after a change only the compiles
# that read the changed file. The variables are those of run.sh,
# and with NIXPKGS also NFCXX_STORE_PATH=PATH, a built nfcxx in the store to use in place of this tree's.
cd "$(dirname "$0")/../.."
root=$PWD fail=0
ok() { echo "ok   $1"; }
bad() { echo "FAIL $1"; [ -z "${2:-}" ] || tail -25 <<<"$2" | cut -c1-400; fail=1; }
if [ -n "${NIX:-}" ]; then N=$NIX; export NIX_CONFIG="${NIX_CONFIG:-}"$'\n''extra-experimental-features = nix-command flakes'
else ./nfcxx nix --version > /dev/null || exit 1; N=$root/build/nfcnix; fi
tmp=$(mktemp -d); trap 'rm -rf "$tmp"' EXIT
have=; [ -z "${NFCXX_STORE_PATH:-}" ] || have="(f: p: { nfcxx = builtins.storePath \"$NFCXX_STORE_PATH\"; })"
if [ -n "${NIXPKGS:-}" ]; then src="import $NIXPKGS { config = { }; overlays = [ (import $root/nix/overlay.nix) $have ]; }"
else src="(builtins.getFlake \"git+file://$root?shallow=1\").legacyPackages.\${builtins.currentSystem}"; fi
# STAMP makes the sources new ones, so that a second run of this test in the same store builds something
stamp=$(date +%s%N)
cat > "$tmp/t.nix" <<NIX
let
  pkgs = $src;
  prog = edit: import $root/tests/nix-package/units { inherit pkgs; edit = ''
    for f in a/one.cpp two.cpp three.c gen.cpp main.cpp; do echo "/* $stamp */" >> \$f; done
    '' + edit; };
  inc = edit: pkgs.nfcxxIncremental { units = 64; } (prog edit);
in {
  plain = prog "";
  first = inc "";
  source = inc "echo 'int more;' >> three.c";
  header = inc "echo '#define EDG_ONLY 5' > inc/edg.h";
  asked = inc "touch inc/absent.h";
  gone = inc "echo '#error x' >> main.cpp";
}
NIX
build() { "$N" build --impure --extra-experimental-features ca-derivations -f "$tmp/t.nix" "$1" -o "$tmp/$1" -L 2>&1; }
units() { grep -v 'is left to' <<<"$1" | sed -n 's/.*> nfcxx unit: source//p; s/.*> nfcxx unit: src//p' | sort | tr '\n' ' '; }
says() { [ "$2" = "$3" ] && ok "$1" || bad "$1" "got  $2"$'\n'"want $3"$'\n'"${4:-}"; }

plain=$(build plain) || { bad "without it" "$plain"; exit 1; }
out=$(build first) && ok "a first build" || { bad "a first build" "$out"; exit 1; }
says "... its units" "$(units "$out")" "/a/one.cpp /gen.cpp /main.cpp /three.c " "$out"
grep -q 'nfcxx units: 4 taken, 2 compiled here' <<<"$out" && ok "... and what is left: a use of \$out, and of a header that a program of the build makes" || bad "... and what is left" "$out"
grep -q "goes on from the plan's configured tree" <<<"$out" && ok "... configured once" || bad "... configured once" "$out"
says "... its output" "$("$N" shell --impure --extra-experimental-features ca-derivations -f "$tmp/t.nix" first -c x 2> "$tmp/err")" "1 2 3 7" "$(cat "$tmp/err")"
# the two programs are the same but for their own store path
[ -s "$(readlink "$tmp/plain")/bin/x" ] || bad "the program is there"
norm() { sed "s/$(basename "$(readlink "$tmp/$1")" | cut -c1-32)/$(printf 'e%.0s' {1..32})/g" "$(readlink "$tmp/$1")/bin/x" | sha256sum; }
says "... the same program as without it" "$(norm first)" "$(norm plain)"
for t in "source|/three.c |1 2 3 7" "header|/a/one.cpp |5 2 3 7" "asked|/a/one.cpp |100 2 3 7"; do
  IFS='|' read -r name want run <<<"$t"
  out=$(build "$name") || bad "a change: $name" "$out"
  says "a change: $name" "$(units "$out")" "$want" "$out"
  says "... its output" "$("$N" shell --impure --extra-experimental-features ca-derivations -f "$tmp/t.nix" "$name" -c x 2> "$tmp/err")" "$run" "$(cat "$tmp/err")"
done
out=$(build gone) && bad "an error in a source" "$out" || { grep -q '#error' <<<"$out" && ok "an error in a source is the package's build's" || bad "an error in a source" "$out"; }
exit $fail
