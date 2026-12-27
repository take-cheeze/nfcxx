#!/usr/bin/env bash
# "nix bundle", builtins.fetchClosure, fingerprints of flakes and the commands from before "nix" (docs/notes/nix.md): misc.sh NFCNIX
# prints what they give, and misc.sh alone what stock Nix does, which is misc.expected. Run it in a new directory, with the
# sandbox-paths of run.sh in NIX_CONFIG.
d=$PWD
if [ $# = 0 ]; then
  nix() { command nix "$@"; }; old() { "$@"; }; stock=1   # in the machine's store: Nix builds nothing in a store below /tmp
else tool=$1; nix() { "$tool" "$@"; }; old() { "$tool" "$@"; }; fi
export NIX_CONFIG="$NIX_CONFIG
extra-experimental-features = nix-command flakes fetch-closure"
unset NIX_PATH
# what a command prints (errors: whether there is one), its exit code, and the links that it makes
p() {
  local o rc; o=$("$@" 2>err); rc=$?
  [ -z "$o" ] || sed "s,$d,D,g" <<<"$o"
  [ $rc = 0 ] || echo "exit $rc"
  for l in *; do if [ -L "$l" ]; then echo "$l -> $(basename "$(readlink "$l")")"; unlink "$l"; fi; done
}
t() { echo "--- $*" | sed "s,$d,D,g"; p "$@"; }
git() { command git -c user.name=t -c user.email=t@example.org -c init.defaultBranch=main "$@"; }

echo "=== bundle"
mkdir flake bundler links
cat > flake/flake.nix <<'F'
{ outputs = { self }: let d = n: x: derivation ({ name = n; system = "x86_64-linux"; builder = "/bin/sh"; args = [ "-c" "echo hi-${n} > $out" ]; } // x); in {
  packages.x86_64-linux = { default = d "pk-1.0" { }; other = d "other" { }; };
  apps.x86_64-linux.prog = { type = "app"; program = "${d "prog" { }}"; };
  apps.x86_64-linux.other = { type = "app"; program = "${d "otherapp" { }}"; };
  v = 5; }; }
F
cat > bundler/flake.nix <<'F'
{ outputs = { self }: let
    d = n: x: derivation { name = n; system = "x86_64-linux"; builder = "/bin/sh"; args = [ "-c" "echo ${x} > $out" ]; }; in rec {
  bundlers.x86_64-linux = {
    default = p: d "bundle-${p.name or p.type}" (p.program or p); two = p: d "two" (p.program or p);
    str = p: "x"; set = p: { a = 1; }; attrs = 5; noname = p: removeAttrs (d "nn" "z") [ "name" ];
    multi = p: derivation { name = "multi"; system = "x86_64-linux"; outputs = [ "bin" "out" ]; builder = "/bin/sh"; args = [ "-c" "echo a > $out; echo b > $bin" ]; }; };
  top = p: d "top" (p.program or p); }; }
F
cp -r bundler old; sed -i 's/bundlers.x86_64-linux = /all = /; s/top = .*/defaultBundler.x86_64-linux = all.two; }; }/' old/flake.nix
cd links; B=path:$d/bundler F=path:$d/flake
t nix bundle --bundler $B $F
t nix bundle --bundler $B $F#prog
t nix bundle --bundler $B $F#other
t nix bundle --bundler $B#two $F
t nix bundle --bundler $B#top $F -o lnk
t nix bundle --bundler path:$d/old $F
t nix bundle --bundler $B#multi $F
for x in str set attrs noname nope; do t nix bundle --bundler $B#$x $F; done
t nix bundle --bundler $B $F#v
t nix bundle --bundler $B $F#nope
t nix bundle --bundler $B $F --json
cd ..

echo "=== fetchClosure"
mkdir web; cat > c.nix <<'F'
let d = n: x: derivation { name = n; system = "x86_64-linux"; builder = "/bin/sh"; args = [ "-c" "echo ${x} > $out" ]; }; in { a = d "a" "a"; b = d "b" (d "a" "a"); }
F
ia=$(nix build --no-link --print-out-paths -f c.nix b 2>err)
echo content > file; ca=$(nix store add file 2>err); flat=$(nix store add-file file 2>err)
nix key generate-secret --key-name k > sec; nix key convert-secret-to-public < sec > pub
nix copy --to "file://$d/web?secret-key=$d/sec&compression=none" $ia $ca $flat 2>err
: > log; python3 -u -m http.server --bind 127.0.0.1 --directory web 0 > log 2>/dev/null & server=$!
until u=http://127.0.0.1:$(sed -n 's/.* port \([0-9]*\) .*/\1/p' log); [ "$u" != http://127.0.0.1: ]; do sleep 0.05; done
other=$d/other
c() {   # ARGUMENTS EXPRESSION [FLAGS...]: fetchClosure in an empty store; X stands for the call
  local x="(builtins.fetchClosure { $1 })" a=$1 e=$2; shift 2
  echo "--- $a ${e//X/fetchClosure}" | sed "s,$d,D,g;s,$u,U,g"; mkdir -p $other
  p nix eval --store "${stock:+local?root=}$other" --raw "$@" --expr "${e//X/$x}"
  chmod -R u+w $other; rm -rf "${other:?}"
}
s="fromStore = \"$u\";" key=(--option trusted-public-keys "$(cat pub)")
c "$s fromPath = $ca;" X --impure
c "$s fromPath = $ca;" 'builtins.readFile X'
c "$s fromPath = \"$ca\";" 'builtins.toJSON (builtins.getContext X)' --impure
c "$s fromPath = $ca; toPath = $ca;" X --impure
c "$s fromPath = $flat;" X --impure
c "$s fromPath = $flat; toPath = $flat;" X --impure
c "$s fromPath = $ca; inputAddressed = true;" X --impure
c "$s fromPath = $ia;" X --impure "${key[@]}"
c "$s fromPath = $ia; inputAddressed = true;" X --impure "${key[@]}"
c "$s fromPath = $ia; inputAddressed = true;" 'builtins.readFile X' "${key[@]}"
c "$s fromPath = $ia; inputAddressed = true;" X --impure
c "$s fromPath = $ia; inputAddressed = true; toPath = $ia;" X --impure "${key[@]}"
# rewritten: without a trusted key, and the old paths stay out
new=$(nix store make-content-addressed --json $ia 2>err | sed 's/.*:"//;s/".*//')
c "$s fromPath = $ia; toPath = $new;" X --impure
c "$s fromPath = $ia; toPath = $new;" 'builtins.readFile X'
nix eval --store "${stock:+local?root=}$other" --raw --expr "builtins.fetchClosure { $s fromPath = $ia; toPath = $new; }" >/dev/null 2>err
for x in $ia $new; do echo "--- in the store: $x"; p nix path-info --offline --store "${stock:+local?root=}$other" $x; done
chmod -R u+w $other; rm -rf "${other:?}"
c "$s fromPath = $ia; toPath = $ca;" X --impure
c "$s fromPath = $ia; toPath = \"\";" X --impure
c "$s fromPath = $ca; toPath = \"\";" X --impure
c "$s fromPath = $flat; toPath = $ca;" X --impure
c "fromPath = $ca;" X --impure
c "$s" X --impure
c "$s fromPath = $ca; x = 1;" X --impure
c "fromStore = \"file://$d/web\"; fromPath = $ca;" X --impure
c "fromStore = \"$u?a=b\"; fromPath = $ca;" X --impure
c "$s fromPath = /nix/store/00000000000000000000000000000000-x;" X --impure
c "$s fromPath = $ca;" 'toString (builtins ? fetchClosure)' --option extra-experimental-features ''
kill $server

echo "=== fingerprints"
m() { echo "--- $*" | sed "s,$d,D,g"; nix flake metadata --no-write-lock-file "$@" 2>/dev/null | sed "s,$d,D,g;s/\x1b\[[0-9;]*m//g"; }
mkdir -p repo/sub one; cd repo; git init -q; echo '{ outputs = _: { }; }' | tee flake.nix sub/flake.nix > ../one/flake.nix; echo x | tee gone kept > sub/f
git add .; git commit -qm 1; cd ..; touch -d '2024-05-06T07:08:09Z' one/flake.nix one; export TZ=UTC
one=path:$d/one repo=git+file://$d/repo
m $one; m $one --json; m $repo; m $repo --json; m "$repo?dir=sub"; m "$repo?shallow=1"; m "$repo?submodules=1&lfs=1"; m "$repo?exportIgnore=1"; m "$repo?submodules=1" --json
cd repo; echo y >> sub/f; unlink gone; mkdir a a.b 'a b'; for x in a/z a.b/z a-z 'a b/é'; do echo "$x" > "$x"; done; ln -s kept l; chmod +x kept; echo no > untracked
git add a a.b a-z 'a b' l; cd ..
m $repo; m $repo --json; m "$repo?submodules=1"; m "$repo?dir=sub"
mkdir new; cd new; git init -q; cp ../one/flake.nix .; git add .; cd ..; m git+file://$d/new | grep -v Last

echo "=== old commands"
cat > default.nix <<'F'
{ x ? "dflt" }:
let mk = name: attrs: derivation ({ inherit name; system = "x86_64-linux"; builder = "/bin/sh"; outputs = [ "out" ]; inherit x;
  args = [ "-c" "for o in $outputs; do eval echo \"$name $x $dep\" \">\\$$o\"; done" ]; } // attrs);
in rec {
  a = mk "a" { }; b = mk "b" { outputs = [ "out" "dev" ]; dep = a; }; dup = a; n = 5; "1x" = mk "no" { }; l = [ a b ];
  nested = { recurseForDerivations = true; c = mk "c" { dep = b.dev; }; }; hidden = { d = mk "d" { }; }; f = { y ? "z" }: mk "f${y}" { };
}
F
echo 'derivation { name = "s"; system = "x86_64-linux"; builder = "/bin/sh"; args = [ "-c" "echo hi > $out" ]; }' > one.nix
mkdir tar; cp one.nix tar/default.nix; tar czf t.tgz tar
bad='derivation { name = "bad"; system = "x86_64-linux"; builder = "/bin/sh"; args = [ "-c" "exit 3" ]; }'
B() { t old nix-build "$@"; }; I() { t old nix-instantiate "$@"; }; Q() { t old nix-store "$@"; }; P() { t old nix-prefetch-url "$@"; }
B; B -A b -A a; B one.nix ./tar; B -A nested; B -A l; B -A hidden; B -A b.dev -A a -o foo; B -A b.all; B -A b --no-out-link; B -A f --argstr y q
B -A f.y; B -A n; B -A nope; B -E "$bad"; B --dry-run -A a --argstr x new; B -E '{ z ? 1 }: import ./one.nix'; B --arg x '"hey"' -A a; B nofile.nix
B -A l.0 -Q -j1 -k; B -A l.7; B -A 'nested."c"'; B '<one>' -I one=$d/one.nix; B file://$d/t.tgz; B --bogus; B $(old nix-instantiate one.nix 2>err)
I; I -A b -A b.dev; I --add-root foo -A b -A a; I --add-root foo --indirect -A b.dev; I -E 'import ./one.nix'
v='{ a = 1; b = [ (1+1) "x" ]; f = x: x; g = null; "h i" = 1.5; }'
I --eval -E "$v"; I --eval --strict -E "$v"; I --eval --strict --json -E '{ a = 1; b = [ (1+1) "x" ]; }'; I --eval --raw -E '"a\nb"'; I --eval -A a.name -A n
I --eval -E '{ z ? 4 }: z'; I --eval -E '{ z ? 4 }: z' --arg z 7; I --eval -E 'throw "x"'; I --eval -E '[ 1 2 ]' '"b"'; I --find-file one -I one=$d/one.nix
I --find-file nope; echo '1+1' > e; I --eval - < e; I --eval file://$d/t.tgz -A name
b=$(old nix-build -A b --no-out-link 2>err) drv=$(old nix-instantiate -A b 2>err) a=$(old nix-build -A a -o a 2>err) c=$(old nix-build -A nested --no-out-link 2>err)
cdrv=$(old nix-instantiate -A nested.c 2>err)
for q in --outputs --references --requisites -R --referrers --referrers-closure --deriver -d --hash --size --bogus; do Q -q $q $b; Q --query $q $drv; done
Q -q --references $c $b; Q -q --requisites $c $a; Q -q --binding name $drv; Q -q -b nope $drv; Q -qR $c; Q -q --requisites --include-outputs $cdrv
Q -qu --references $drv; Q -q $b; Q -q --references --size $b; Q -q --references /nix/store/00000000000000000000000000000000-x; Q -q --references /etc
Q -q --references $b/x; Q -r $drv; Q -r "$drv!dev"; Q -r "$drv!dev,out"; Q -r "$drv!no"; Q --realise $b $a; Q -r $drv --add-root foo; Q -r $a $b --add-root foo
Q -r $(old nix-instantiate -E "$bad" 2>err); Q --add one.nix; Q; Q --bogus; echo "--- dump"; old nix-store --dump one.nix | sha256sum
cp one.nix file.txt
P file://$d/file.txt; P --print-path file://$d/file.txt; for h in sha512 sha1 md5 foo; do P --type $h file://$d/file.txt --print-path; done
P --name zz file://$d/file.txt --print-path; P --executable file://$d/file.txt --print-path; P --unpack file://$d/t.tgz --print-path
h=$(old nix-prefetch-url file://$d/file.txt 2>err); P file://$d/file.txt $h; P file://$d/file.txt ${h/[0-9]/x}; P file://$d/gone $h --name file.txt; P file://$d/gone; P; P --bogus x
