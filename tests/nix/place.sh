#!/usr/bin/env bash
# "--store URI" for binary caches, nix nar, config show, realisation, store copy-log and copy-sigs (docs/notes/nix.md, "Stores elsewhere").
# Prints what they say; place.expected is that of stock Nix 2.34.6.
#   place.sh        runs the stock "nix" on the PATH, in a store of its own
#   place.sh NIX    runs "nfcxx nix" (build/nfcnix), whose store NFCXX_NIX_STORE is
# It works in the current directory, which has to be empty.
N=${1:-}
D=$PWD
export NIX_CONFIG="${NIX_CONFIG:-}
experimental-features = nix-command flakes ca-derivations
require-sigs = false
max-jobs = 2"
if [ -n "$N" ]; then nix() { "$N" "$@"; }; s=(); root=$NFCXX_NIX_STORE
else export NIX_CONFIG="$NIX_CONFIG
build-dir = /nix/var/nix/builds"   # it wants no folder below one that all can write to
  root=$D/stock; s=(--store "local?root=$root"); nix() { command nix "$@"; }; fi
clean() { sed "s|$D|D|g; s|\"--json' without.*||; s/«unknown»//" | grep -v "^warning: '--json' without"; }
t() {   # what it prints and whether it works; the words of errors are each program's own
  echo "--- nix $* " | sed "s|$D|D|g; s|--store local?root=D/stock ||; s|local?root=D/two|D/two|; s|k1:[^ ]*|k1|; s| $||"
  o=$(nix "$@" 2>err); rc=$?
  [ -z "$o" ] || clean <<<"$o"
  [ $rc = 0 ] || echo "exit $rc"
}
said() { grep -E "$1" err | clean; }

mkdir -p a/b/c; echo hi > a/f; echo '#!x' > a/b/x; chmod +x a/b/x; ln -s f a/l; : > a/b/c/e
nix nar pack a > a.nar; nix nar pack a/f > f.nar; sha256sum a.nar f.nar
for x in "ls a.nar /" "ls a.nar /b -l" "ls -R a.nar /" "ls -lR a.nar b" "ls -d a.nar /b" "ls --json -R a.nar /" "ls --json a.nar /" "ls --json a.nar /l" \
         "ls a.nar /f" "ls -l a.nar /l" "ls f.nar /" "ls a.nar /no" "cat a.nar /f" "cat a.nar /b" "cat a.nar /l" "cat a.nar /l/x" "cat f.nar /" "ls a.nar"; do t nar $x; done

cat > d.nix <<'E'
let sh = name: args: s: derivation ({ inherit name; system = "x86_64-linux"; builder = "/bin/sh"; PATH = "/bin"; args = [ "-c" s ]; } // args);
in rec {
  a = sh "a" { } "echo hello from a; mkdir -p $out/bin; echo aaaa > $out/bin/a; chmod +x $out/bin/a; ln -s a $out/bin/l; echo 1 > $out/z";
  b = sh "b" { inherit a; } "echo hello from b; echo $a > $out";
  ca = sh "caq" { __contentAddressed = true; outputHashMode = "recursive"; outputHashAlgo = "sha256"; } "echo hi > $out";
  silent = sh "silent" { } "echo one; sleep 30; echo two > $out";
  slow = sh "slow" { } "while :; do echo x; sleep 0.1; done";
  loud = sh "loud" { } "while :; do echo xxxxxxxxxxxxxxxxxxxxxxxxxxxxxxx; done";
}
E
c=file://$D/cache
b=$(nix build "${s[@]}" -f d.nix b --no-link --print-out-paths 2>err) || cat err
a=$(nix eval "${s[@]}" --raw -f d.nix a.outPath); d=$(nix eval "${s[@]}" --raw -f d.nix b.drvPath)
nix key generate-secret --key-name k1 > k1; nix key generate-secret --key-name k2 > k2
nix copy "${s[@]}" --to "$c?compression=none&secret-key=$D/k1" $b 2>/dev/null; nix copy "${s[@]}" --derivation --to "$c?compression=none" $d 2>/dev/null
t path-info --store $c $b; t path-info --store $c -r $b; t path-info --store $c -rsSh $b; t path-info --store $c /nix/store/00000000000000000000000000000000-x
for x in "$b" "-S $b"; do nix path-info --store $c --json --json-format 1 $x 2>/dev/null | sed 's/"k1:[^"]*"/"k1"/g'; done
t path-info --store $c --all
t store info --store $c; t store info --store $c --json
t store ls --store $c $a; t store ls -lR --store $c $a; t store ls --json -R --store $c $a/bin; t store ls --store $c $a/no; t store ls -l --store $c $a/bin/a
t store cat --store $c $a/bin/a; t store cat --store $c $a/bin
nix store dump-path --store $c $a | sha256sum
t store verify --store $c -r $b --no-trust; t store verify --store $c -r $b; t store verify --store $c -r $b --trusted-public-keys "$(nix key convert-secret-to-public < k1)"

# signatures and logs
t store copy-sigs "${s[@]}" -s $c -r $b; said imported; t store copy-sigs "${s[@]}" -s $c -r $b; said imported
nix path-info "${s[@]}" --sigs $a | grep -c k1:
t store sign --store $c -k $D/k2 $b; said added; grep -c '^Sig: k2:' cache/$(cut -c12-43 <<<$b).narinfo
t store copy-log "${s[@]}" --to $c $d; ls cache/log | cut -c34-; cat cache/log/*
t store copy-log "${s[@]}" --to $c /nix/store/00000000000000000000000000000000-x.drv
t log --store $c $d
if [ -n "$N" ]; then e=(--store $D/two); else e=(--store "local?root=$D/two"); fi
nix copy --from $c "${e[@]}" $b $d 2>/dev/null
t log "${e[@]}" $d --option substituters ""; t store copy-log "${e[@]}" --from $c $d; t log "${e[@]}" $d --option substituters ""

# settings
t config show cores; t config show no-such-setting; t config show --json cores
t config show substituters --option substituters "https://a.example https://b.example"
t config show system-features --option system-features "b a"; t config show timeout --timeout 7; t config show keep-outputs --option gc-keep-outputs true
t realisation info "${s[@]}" -f d.nix ca; nix build "${s[@]}" --no-link -f d.nix ca 2>/dev/null; t realisation info "${s[@]}" -f d.nix ca; t realisation info "${s[@]}" --json -f d.nix ca

# limits of a build
t build "${s[@]}" --no-link -f d.nix silent --max-silent-time 1; said "timed out" | sed "s/ of silence//; s/.*\(timed out.*\)/\1/; s/;.*//"
t build "${s[@]}" --no-link -f d.nix slow --timeout 1; said "timed out" | sed "s/.*\(timed out.*\)/\1/; s/;.*//"
t build "${s[@]}" --no-link -f d.nix loud --option max-build-log-size 10000
# signed as they are built, and the hook
cat > hook <<E
#!/bin/sh
echo "\$OUT_PATHS" >> $D/hooked; basename "\$DRV_PATH" | cut -c34- >> $D/hooked; echo from the hook
E
chmod +x hook
sed -i 's/hello from a/other/' d.nix
nix build "${s[@]}" --no-link -f d.nix b --option post-build-hook $D/hook --option secret-key-files "$D/k1 $D/k2" 2>/dev/null; cat hooked
nix path-info "${s[@]}" --sigs -f d.nix b | grep -o 'k[12]:' | xargs
printf '#!/bin/sh\nexit 3\n' > hook; sed -i 's/hello from b/other/' d.nix
t build "${s[@]}" --no-link -f d.nix b --option post-build-hook $D/hook

# what the collector keeps
g() { nix store gc "${s[@]}" "$@" >/dev/null 2>&1; for x in $b $d; do nix path-info "${s[@]}" --offline $x >/dev/null 2>&1 && echo there || echo gone; done | xargs; }
b=$(nix build "${s[@]}" -f d.nix a --no-link --print-out-paths 2>/dev/null); d=$(nix eval "${s[@]}" --raw -f d.nix a.drvPath)
mkdir -p $root/nix/var/nix/gcroots; ln -s $b $root/nix/var/nix/gcroots/x
g --option keep-derivations true; g --option keep-derivations false
b=$(nix build "${s[@]}" -f d.nix a --no-link --print-out-paths 2>/dev/null)
nix eval "${s[@]}" --raw -f d.nix a.drvPath >/dev/null; rm $root/nix/var/nix/gcroots/x; ln -s $d $root/nix/var/nix/gcroots/x
g --option keep-outputs true; g --option keep-outputs false
