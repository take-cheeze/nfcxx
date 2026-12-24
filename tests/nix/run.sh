#!/usr/bin/env bash
# "nfcxx nix" (tools/nix, docs/notes/nix.md), the user-space Nix.
#   - offline: the language (lang.nix), store paths that stock Nix computed (drv.nix, drv.expected), sandboxed builds (their
#     shell is the host's, bound into the sandbox), flakes with Git and path inputs, lock files, develop, nix-shell, run, shell, the
#     garbage collector, profile, and an unprivileged user (when run as root);
#   - online (skipped without a network, or with NIX_TEST_OFFLINE=1): nixpkgs from the channel, substitution from
#     cache.nixos.org, a rebuild compared with the cache's copy, github: inputs, templates;
#   - with the stock nix on the PATH: derivation paths, lock files and JSON outputs compared, and its "store verify" of our store.
#   TIMES=FILE    appends the milliseconds up to each result to FILE (sort -rn FILE)
#   NIX_SRC=DIR   a checkout of NixOS/nix: runs its tests/functional/lang too (not copied here: it is LGPL)
cd "$(dirname "$0")/../.."
root=$PWD
t=$root/tests/nix
fail=0
tmp=$(mktemp -d "${TMPDIR:-/tmp}/nfcnix-test.XXXXXX")
trap '[ -n "$tmp" ] && chmod -R u+w "$tmp" 2>/dev/null; rm -rf "${tmp:?}"' EXIT
./nfcxx nix --version >/dev/null || exit 1
N=$root/build/nfcnix
export NFCXX_NIX_STORE=$tmp/store HOME=$tmp/home XDG_CONFIG_HOME=$tmp/home/.config XDG_CACHE_HOME=$tmp/home/.cache
unset XDG_DATA_HOME NIX_PATH NIX_CONFIG
export GIT_AUTHOR_NAME=t GIT_AUTHOR_EMAIL=t@example.org GIT_COMMITTER_NAME=t GIT_COMMITTER_EMAIL=t@example.org
export GIT_AUTHOR_DATE='2024-01-02T03:04:05Z' GIT_COMMITTER_DATE='2024-01-02T03:04:05Z'
mkdir -p "$HOME"

last=$EPOCHREALTIME
took() { local n=$EPOCHREALTIME; [ -z "${TIMES:-}" ] || printf '%6d ms  %s\n' $(((${n/./} - ${last/./}) / 1000)) "$1" >> "$TIMES"; last=$n; }
ok()  { took "$1"; echo "ok   $1"; }
bad() { took "$1"; echo "FAIL $1"; [ -z "${2:-}" ] || head -20 <<<"$2" | cut -c1-600; fail=1; }
eq()  { if [ "$2" = "$3" ]; then ok "$1"; else bad "$1" "$(diff <(echo "$2") <(echo "$3"))"; fi; }   # NAME WANT GOT
has() { if [[ $3 == *"$2"* ]]; then ok "$1"; else bad "$1 (no '$2')" "$3"; fi; }                       # NAME PART GOT

if ! out=$($N eval --expr '1 + 1' 2>&1); then
  if [[ $out == *"user namespace"* ]]; then echo "SKIP tests/nix: $out"; exit 0; fi
  bad "start" "$out"; exit 1
fi

# --- the language and store paths --------------------------------------------------------------------------------------
eq "language" "[]" "$($N eval --json -f $t/lang.nix 2>&1)"
[ "$(uname -m)" = x86_64 ] && eq "store paths are stock Nix's" "$(cat $t/drv.expected)" "$($N eval --json -f $t/paths.nix 2>&1)"
eq "raw, apply" "3" "$($N eval --raw --expr '[ 1 2 ]' --apply 'l: toString (builtins.elemAt l 0 + builtins.elemAt l 1)' 2>&1)"
has "an error names its place" "«string»:1:5" "$($N eval --expr '1 + x' 2>&1)"
has "pure evaluation cannot see the file system" "forbidden in pure" "$($N eval --expr 'builtins.readFile "/etc/passwd"' 2>&1)"
eq "hash" "sha256-mOpurQhl..." "$(printf 'hi\n' > $tmp/hi; $N hash file $tmp/hi | cut -c1-15 | sed 's/^sha256-........$/sha256-mOpurQhl.../')"

if [ -n "${NIX_SRC:-}" ]; then
  lang() {
    b=$(basename "$1" .nix); cd "$NIX_SRC/tests/functional" || exit
    flags=$(cat "lang/$b.flags" 2>/dev/null)
    case "$b $flags" in *--*|*\ -*|*print\ *|*timestamps\ *) return ;; esac   # options of nix-instantiate, its output format, TOML dates
    case $b in
    eval-okay-*)
      [ -e "lang/$b.exp" ] || return
      o=$(HOME=/fake-home TEST_VAR=foo NIX_PATH=lang/dir3:lang/dir4 timeout 20 $N eval --impure -f "lang/$b.nix" 2>/dev/null)
      [ "${o//$PWD\//\/pwd\/}" = "$(cat "lang/$b.exp")" ] || echo "$b" ;;
    eval-fail-*|parse-fail-*) timeout 20 $N eval --impure -f "lang/$b.nix" >/dev/null 2>&1; [ $? = 1 ] || echo "$b" ;;
    esac
  }
  export -f lang; export N NIX_SRC
  eq "Nix's own language tests" "" "$(ls "$NIX_SRC"/tests/functional/lang/*.nix | xargs -P 4 -I{} bash -c 'lang {}' | sort)"
fi

# --- builds, offline: the sandbox gets the host's shell and libraries --------------------------------------------------
host=(/bin/sh=$(readlink -f /bin/sh) /bin/bash=$(readlink -f "$(command -v bash)"))
for p in chmod cat ls id touch mkdir ln sleep readlink cut sed; do host+=("/bin/$p=$(readlink -f "$(command -v $p)")"); done
for p in /lib /lib64 /usr/lib /usr/lib64; do [ -d $p ] && host+=("$p=$(readlink -f $p)"); done
export NIX_CONFIG="sandbox-paths = ${host[*]}
flake-registry =
substituters ="
cat > $tmp/b.nix <<'F'
let sh = name: args: script: derivation ({ inherit name; system = builtins.currentSystem; builder = "/bin/sh"; PATH = "/bin"; args = [ "-e" "-c" script ]; } // args);
in rec {
  dep = sh "dep" { } "echo dep > $out";
  modes = sh "modes" { } "mkdir -p $out/a/b; echo > $out/a/f; chmod 111 $out/a/b; chmod 555 $out/a $out";
  multi = sh "multi" { outputs = [ "out" "dev" ]; inherit dep; } "echo $dep > $out; mkdir -p $dev; ln -s $out $dev/out; echo built";
  iso = sh "iso" { inherit dep; } "id -u; cut -d: -f1 /proc/net/dev | sed 1,2d; ls -d /home /root /etc/shadow || true; touch $dep.x || echo no-write; (echo x >> $dep) || echo ro; ls /nix/store; echo $HOME $PWD > $out";
  file = sh "file" { passAsFile = [ "big" ]; big = "BIG"; } "cat $bigPath > $out";
  attrs = sh "attrs" { __structuredAttrs = true; list = [ "a" "b c" ]; m.k = "v"; args = [ "-c" ". \"$NIX_ATTRS_SH_FILE\"; export PATH=/bin; echo \"\${list[1]} \${m[k]}\" > \"\${outputs[out]}\"" ]; builder = "/bin/bash"; } "";
  graph = sh "graph" { exportReferencesGraph = [ "g" multi ]; } "cat g > $out";
  fails = sh "fails" { } "i=0; while [ $i -lt 40 ]; do i=$((i+1)); echo line $i; done; exit 3";
  after = sh "after" { inherit fails; } "echo > $out";
  noout = sh "noout" { } "true";
  badhash = sh "badhash" { outputHash = "sha256-AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA="; outputHashAlgo = null; outputHashMode = "flat"; } "echo hi > $out";
  goodhash = sh "goodhash" { outputHash = "sha256-mOpurQhl/hD2zvLL/8bAHI8qaE/sDNbeNwEvqnQ4+n4="; outputHashAlgo = null; outputHashMode = "flat"; } "echo hi > $out";
  cycle = sh "cycle" { outputs = [ "out" "dev" ]; } "echo $dev > $out; echo $out > $dev";
  disallowed = sh "disallowed" { inherit dep; disallowedReferences = [ dep ]; } "echo $dep > $out";
  random = sh "random" { } "cat /proc/sys/kernel/random/uuid > $out";
  ifd = sh "ifd-${builtins.readFile (sh "n" { } "printf inner > $out")}" { } "echo > $out";
  wide = sh "wide" { deps = map (i: sh "w${toString i}" { } "sleep 0.5; echo ${toString i} > $out") [ 1 2 3 4 5 6 ]; } "cat $deps > $out";
}
F
sum=$(printf 'hi\n' | openssl dgst -sha256 -binary | base64)
sed -i "s|sha256-mOpurQhl/hD2zvLL/8bAHI8qaE/sDNbeNwEvqnQ4+n4=|sha256-$sum|" $tmp/b.nix
b()   { $N build -f $tmp/b.nix "$@" 2>&1; }
out() { cat "$NFCXX_NIX_STORE$($N build -f $tmp/b.nix "$1" --no-link --print-out-paths 2>$tmp/err)" 2>/dev/null || cat $tmp/err; }
cd $tmp
o=$(b 'multi^*' -L); has "build" "multi> built" "$o"
eq "folders of an output are 555" "555 555 555 444" "$(cd "$NFCXX_NIX_STORE$($N build -f $tmp/b.nix modes --no-link --print-out-paths)" && stat -c %a . a a/b a/f | xargs)"
has "result link" "$NFCXX_NIX_STORE/nix/store/" "$(readlink $tmp/result)"; has "result link of an output" "-multi-dev" "$(readlink $tmp/result-dev)"
has "references" "-dep" "$($N path-info -r $tmp/result 2>&1)"
o=$(b iso --no-link -L)
has "sandbox: user" "iso> 1000" "$o"; has "sandbox: only the loopback interface" "iso>     lo" "$o"; has "sandbox: inputs are read-only" "iso> ro" "$o"
if [[ $o == *"iso> /home"* || $o == *"iso> /root"* || $o == *"iso> /etc/shadow"* ]]; then bad "sandbox: host files are hidden" "$o"; else ok "sandbox: host files are hidden"; fi
eq "sandbox: only the inputs are in the store" 1 "$(grep -c 'iso> [a-z0-9]\{32\}-[^.]*$' <<<"$o")"
eq "environment" "/homeless-shelter /build" "$(out iso)"; eq "passAsFile" BIG "$(out file)"; eq "structured attributes" "b c v" "$(out attrs)"
has "exportReferencesGraph" "-dep" "$(out graph)"
o=$(b fails); has "failure: status" "failed with exit code 3" "$o"; has "failure: last lines" "> line 40" "$o"
eq "failure: only the last 25" 25 "$(grep -c '> line' <<<"$o")"; has "log" "line 1" "$($N log -f $tmp/b.nix fails 2>&1)"
has "a failed input stops its users" "fails.drv' failed" "$(b after)"; has "missing output" "failed to produce output path" "$(b noout)"
has "hash mismatch" "got:    sha256-$sum" "$(b badhash)"; eq "fixed output" hi "$(out goodhash)"
has "cycle" "cycle detected" "$(b cycle)"; has "disallowedReferences" "not allowed to refer" "$(b disallowed)"
b random dep --no-link >/dev/null; has "rebuild differs" "may not be deterministic" "$(b random --rebuild --no-link)"; eq "rebuild agrees" 0 "$(b dep --rebuild --no-link >/dev/null; echo $?)"
has "import from derivation" "ifd-inner" "$($N build -f b.nix ifd --no-link --print-out-paths 2>&1)"
eq "parallel builds" "1 2 3 4 5 6" "$(echo $(NIX_CONFIG="$NIX_CONFIG
max-jobs = 6" out wide))"
# two processes that want the same path: one builds it, both get it
cat > c.nix <<'F'
derivation { name = "same"; system = builtins.currentSystem; builder = "/bin/sh"; PATH = "/bin"; args = [ "-c" "sleep 1; echo > $out" ]; }
F
for i in 1 2; do $N build -f c.nix --no-link --print-out-paths > same.$i 2> same.err$i & done; wait
eq "concurrent builds of one derivation" "$(cat same.1) 1" "$(cat same.2) $(cat same.err? | grep -c '^building')"

# --- flakes, offline ---------------------------------------------------------------------------------------------------
mkdir -p $tmp/lib $tmp/f/sub $tmp/f/pkg
cat > lib/flake.nix <<'F'
{ outputs = { self }: { lib.greet = n: "hello ${n}"; r = self.rev or "none"; }; }
F
echo '{ inputs.lib = { }; outputs = { self, lib }: { x = lib.lib.greet "sub"; }; }' > f/pkg/flake.nix
echo raw > f/sub/file
cat > f/flake.nix <<F
{ description = "test";
  inputs.lib.url = "git+file://$tmp/lib"; inputs.pkg = { url = "path:./pkg"; inputs.lib.follows = "lib"; }; inputs.raw = { url = "path:./sub"; flake = false; };
  outputs = { self, lib, pkg, raw }: let system = "$($N eval --raw --impure --expr builtins.currentSystem)";
    sh = name: args: script: derivation ({ inherit name system; builder = "/bin/bash"; PATH = "/bin"; args = [ "-e" "-c" script ]; } // args);
    stdenv = sh "stdenv" { } "mkdir -p \$out; echo 'export FROM_STDENV=1; phase() { echo in-phase; }; arr=(1 \"2 3\")' > \$out/setup";
  in {
    packages.\${system} = { default = self.packages.\${system}.hello; hello = sh "hello-1.0" { } "mkdir -p \$out/bin; echo '#!/bin/sh
echo \"hello \$*\"' > \$out/bin/hello; chmod +x \$out/bin/hello" // { meta.description = "says hello"; }; };
    devShells.\${system}.default = sh "shell" { inherit stdenv; FOO = "a 'b' \"c\"\n\t\\\\"; shellHook = "echo hook"; outputs = [ "out" "dev" ]; } "";
    apps.\${system}.app = { type = "app"; program = "\${self.packages.\${system}.hello}/bin/hello"; };
    checks.\${system}.good = sh "good" { } "echo > \$out";
    templates.default = { path = ./sub; description = "a template"; };
    info = { greet = lib.lib.greet "f"; pkg = pkg.x; raw = builtins.readFile "\${raw}/file"; lib = lib.r; rev = self.rev or self.dirtyRev or "none"; inherit (self) lastModified narHash; };
  }; }
F
sed -i "s/PATH = \"\/bin\"; args = \[ \"-e\"/PATH = \"\/bin\"; args = [ \"-e\"/" f/flake.nix
(cd lib && git init -q -b main && git add . && git commit -qm 1)
(cd f && git init -q -b main && git add .)
cd $tmp/f
o=$($N flake lock 2>&1); has "lock: says what it added" "Added input 'lib'" "$o"
rev=$(git -C ../lib rev-parse HEAD)
eq "lock file" "7 $rev 1704164645 [\"lib\"] [] false" "$(python3 - <<'P'
import json
l=json.load(open("flake.lock")); n=l["nodes"]
print(l["version"], n["lib"]["locked"]["rev"], n["lib"]["locked"]["lastModified"], json.dumps(n["pkg"]["inputs"]["lib"]), json.dumps(n["pkg"]["parent"]), json.dumps(n["raw"]["flake"]))
P
)"
git add . && git commit -qm 1
eq "lock files are stock Nix's" "$(cat $t/locks.expected)" "$(mkdir $tmp/locks; cd $tmp/locks; $t/locks.sh $N 2>&1)"
eq "registries and lock files are stock Nix's" "$(cat $t/registry.expected)" "$(mkdir $tmp/registry; cd $tmp/registry; $t/registry.sh $N 2>&1)"
eq "access tokens and netrc" "$(cat $t/tokens.expected)" "$(mkdir $tmp/tokens; cd $tmp/tokens; $t/tokens.sh $N 2>&1)"
cp flake.lock ../lock1; $N flake lock 2>/dev/null; eq "lock: stable" "$(cat ../lock1)" "$(cat flake.lock)"
q() { $N eval --json ".#info" 2>/dev/null | python3 -c 'import json,sys; d=json.load(sys.stdin); print(*[d[k] for k in sys.argv[1:]])' "$@"; }
eq "inputs" "hello f hello sub raw
 $rev" "$(q greet pkg raw lib)"
eq "self" "$(git rev-parse HEAD) 1704164645" "$(q rev lastModified)"
echo changed > sub/file; has "a dirty tree" "$(git rev-parse HEAD)-dirty" "$(q rev)"; eq "a dirty tree's files" "changed" "$(q raw)"
echo > untracked; has "untracked files are not in the flake" "does not exist" "$($N eval --expr "builtins.readFile ((builtins.getFlake \"git+file://$tmp/f\") + \"/untracked\")" --impure 2>&1)"
mkdir -p ../holds/dir; echo '{ outputs = _: { v = "ok"; s = builtins.path { path = ./.; name = "s"; }; }; }' > ../holds/flake.nix; ln -s holds ../link
o=$(cd ../holds; NFCXX_NIX_STORE= timeout 20 $N eval --store ./dir/s .#v 2>&1; timeout 20 $N eval --store ./dir/s ../link#v 2>&1)
eq "a store in the flake's folder is refused" "2 0" "$(grep -c "the store.*is inside it" <<<"$o") $(ls ../holds/dir/s/nix/store | grep -c source)"
f='path: type: baseNameOf path != "dir"'
eq "a store in a folder that a filter leaves out" "true" "$(cd ../holds; $N eval --store ./dir/s --impure --expr "builtins.pathExists (builtins.filterSource ($f) $tmp/holds)" 2>&1)"
has "a store in a folder that a filter keeps" "is inside it" "$(cd ../holds; timeout 20 $N eval --store ./dir/s --impure --expr "builtins.filterSource (path: type: true) $tmp/holds" 2>&1)"
(cd ../lib && git commit -q --allow-empty -m 2)
eq "update: not without being asked" "$rev" "$(q lib)"
$N flake update lib 2>/dev/null; eq "update" "$(git -C ../lib rev-parse HEAD)" "$(q lib)"
eq "override-input" "none" "$($N eval --raw --override-input lib path:$tmp/lib .#info.lib 2>/dev/null)"
eq "run" "hello a b c" "$($N run . -- a 'b c' 2>/dev/null)"; eq "run an app" "hello x" "$($N run .#app x 2>/dev/null)"
eq "shell" "hello s" "$($N shell .#hello -c hello s 2>/dev/null)"
eq "enter" "hello e" "$($N enter -- "$($N build --no-link --print-out-paths 2>/dev/null)/bin/hello" e 2>&1)"
o=$($N develop -c bash -c 'echo "[$FOO] $FROM_STDENV $IN_NIX_SHELL $(type -t phase)"' 2>/dev/null)
eq "develop" $'hook\n[a \'b\' "c"\n\t\\] 1 impure ' "$o"
eq "print-dev-env" "in-phase 2 3" "$($N print-dev-env > ../env 2>/dev/null; bash -c 'source ../env >/dev/null; echo $(phase) "${arr[1]}"')"
eq "env shell, set and keep variables" "9 1 none" "$(X=1 Y=2 $N env shell .#hello -i -k X --set-env-var Z 9 -c /bin/sh -c 'echo $Z $X ${Y-none}' 2>/dev/null)"
eq "unset a variable" "none 2" "$(X=1 Y=2 $N develop --unset-env-var X -c bash -c 'echo ${X-none} $Y' 2>/dev/null | tail -n1)"
has "unset with -i" "does not make sense with" "$($N run -i -u X . 2>&1)"; has "keep without -i" "does not make sense without" "$($N shell --keep-env-var X .#hello -c true 2>&1)"
has "set twice" "ambiguous" "$($N run -s X 1 -s X 2 . 2>&1)"; has "set and unset" "cannot unset" "$($N run -s X 1 -u X . 2>&1)"

# --- phases of develop, nix-shell: a nixpkgs with what they use of it -----------------------------------------------------
mkdir -p $tmp/sh/nixpkgs/stdenv $tmp/sh/empty; cd $tmp/sh
cat > nixpkgs/stdenv/setup <<'F'
PATH=
for i in ${buildInputs-}; do PATH=$PATH$i/bin:; done
PATH=$PATH/bin
runHook() { if declare -F "$1" >/dev/null; then $1; else eval "${!1-}"; fi; }
unpackPhase() { echo unpacked; }
buildPhase() { echo "made $foundMakefile $out"; }
checkPhase() { return 4; }
installPhase() { mkdir -p $out; echo installed > $out/file; }
F
cat > nixpkgs/default.nix <<'F'
{ config ? { }, ... }: let
  sh = name: args: script: derivation ({ inherit name; system = builtins.currentSystem; builder = "/bin/bash"; PATH = "/bin"; outputs = [ "out" ]; args = [ "-e" "-c" script ]; } // args);
  pkgs = rec {
    inherit pkgs; stdenv = "${./stdenv}"; runCommandCC = name: args: sh name ({ inherit stdenv; } // args); mk = args: runCommandCC "mk" args "echo > $out";
    tool = n: sh n { } "mkdir -p $out/bin; echo 'echo ${n} $*' > $out/bin/${n}; chmod +x $out/bin/${n}"; t1 = tool "t1"; sub.t2 = tool "t2"; named = tool config.name;
  };
in pkgs
F
cat > shell.nix <<'F'
{ y ? "d", inNixShell ? false, pkgs ? import <nixpkgs> { } }: pkgs.mk { inherit y inNixShell; e = builtins.getEnv "IN_NIX_SHELL"; t = pkgs.t1; configurePhase = "echo conf"; installCheckPhase = "exit 5"; }
  // { alt = pkgs.mk { y = "alt"; }; }
F
export NIX_PATH=nixpkgs=$tmp/sh/nixpkgs
d() { $N develop -f shell.nix "$@" 2>/dev/null </dev/null; echo "rc $?"; }
eq "develop: phases" "unpacked rc 0 conf rc 0 made 1 $PWD/outputs/out rc 0 rc 0 rc 5 rc 0 installed made 1 $PWD/outputs/out rc 0" \
  "$(echo $(d --unpack; d --configure; d --build; d --check; d --installcheck; d --install; cat outputs/out/file; d --phase build))"
has "develop: a phase that is not there" "no phase 'nope'" "$($N develop -f shell.nix --phase nope 2>&1)"
has "develop: a phase and a command" "both '--command' and '--phase'" "$($N develop -f shell.nix --build -c true 2>&1)"; has "phases are develop's" "unrecognised flag" "$($N build --check 2>&1)"
o=$($N develop -f shell.nix --redirect t ./mine -c bash -c 'echo "t=$t"' 2>&1); has "develop: redirect" "t=$PWD/mine" "$o"; has "develop: redirect says so" "redirecting '/nix/store/" "$o"
has "print-dev-env: redirect" "t='$PWD/mine'" "$($N print-dev-env -f shell.nix --redirect t mine 2>&1)"
has "redirect: a path that is not used" "is not used" "$($N print-dev-env -f shell.nix --redirect alt mine 2>&1)"; has "redirect and --json" "does not apply" "$($N print-dev-env -f shell.nix --json --redirect t mine 2>&1)"
n() { $root/nfcxx nix-shell "$@" </dev/null 2>err || { local rc=$?; cat err; return $rc; }; }   # its messages only when it fails
eq "nix-shell -p" "t1 a b t2 my" "$(echo $(n -p t1 sub.t2 'tool "my"' --run 't1 a b; t2; my'))"
eq "nix-shell --arg" "cfg" "$(n -p named --arg config '{ name = "cfg"; }' --run cfg)"
eq "nix-shell --pure" "pure none 1 /bin 3" "$(X=1 Y=2 n --pure --keep X -p --run 'echo $IN_NIX_SHELL ${Y-none} $X $PATH') $(n -p --run 'exit 3' >/dev/null; echo $?)"
shells() {
  for a in '-p "x"|echo $buildInputs $out $name $IN_NIX_SHELL' '|echo $y $inNixShell $e $out' '--argstr y z|echo $y $out' '-A alt shell.nix|echo $y $out' '--pure|echo $e' '-E import(./shell.nix){y="E";}|echo $y'; do
    "$@" ${a%%|*} --run "${a#*|}" 2>/dev/null </dev/null; echo "rc $?"
  done
  "$@" --command 'echo $y; exit 4' 2>/dev/null </dev/null; echo "rc $?"; "$@" --run false 2>/dev/null; echo "rc $?"
}
shells $root/nfcxx nix-shell > ours
eq "nix-shell: files, attributes, expressions" "x shell impure rc 0 d 1 impure rc 0 z rc 0 alt rc 0 pure rc 0 E rc 0 d rc 4 rc 1" "$(echo $(sed 's, */nix/store/[^ ]*,,g' ours))"
if command -v nix-shell >/dev/null; then eq "stock: nix-shell" "$(shells nix-shell)" "$(cat ours)"; fi
has "nix-shell: no file" "no 'shell.nix' or 'default.nix'" "$(cd empty; n --run true)"; has "nix-shell: other flags" "unrecognised flag '--json'" "$(n --json)"
printf '#!/usr/bin/env nix-shell\n' > script; has "nix-shell: a script's interpreter" "not implemented" "$(n script)"
ln -s $N nix-shell; eq "nix-shell: a link of that name" d "$(./nix-shell --run 'echo $y' 2>/dev/null)"
if command -v script >/dev/null; then has "nix-shell: a terminal" "in d impure" "$( (echo 'echo in $y $IN_NIX_SHELL'; echo exit; sleep 1) | script -qec "./nix-shell --command 'return'" /dev/null 2>&1)"; fi
eq "develop, nix-shell: nothing is left" "" "$(ls $NFCXX_NIX_STORE/nix/var/nix/tmp | grep '^rc')"
unset NIX_PATH; cd $tmp/f
o=$($N flake show 2>/dev/null); has "flake show" "hello: package 'hello-1.0'" "$o"; has "flake show: templates" "template: a template" "$o"
has "flake metadata" "Revision:" "$(git commit -qam 2; $N flake metadata 2>&1)"
eq "flake check" 0 "$($N flake check >/dev/null 2>../err; echo $?)"
$N flake new -t . ../new >/dev/null 2>&1; eq "flake new" changed "$(cat ../new/file)"
has "a missing attribute" "does not provide attribute" "$($N build .#nope 2>&1)"

# --- Git inputs ---------------------------------------------------------------------------------------------------------------
eq "Git options are stock Nix's" "$(cat $t/git.expected)" "$(mkdir $tmp/git; cd $tmp/git; MORE=1 $t/git.sh $N 2>&1)"
export GIT_CONFIG_NOSYSTEM=1   # no filters and hooks of git-lfs
g() { GIT_CONFIG_GLOBAL=$tmp/git/gitconfig $N eval --impure "$@" 2>&1; }
top=$tmp/git/main key=$(cut -d' ' -f2 $tmp/git/key2.pub)
(cd $top; echo dirty >> secret; echo dirty > sub/sub.txt; echo dirty > sub/deep/deep.txt)
names='builtins.concatStringsSep " " (builtins.attrNames (builtins.readDir f))'
has "a dirty tree: export-ignore" ".gitattributes .gitmodules file.big flake.nix inside rules run.big subst text.crlf" "$(g --raw --expr "let f = builtins.fetchGit $top; in $names")"
has "a dirty tree: submodules" "dirty dirty" "$(g --raw --expr "let f = builtins.fetchGit { url = $top; submodules = true; }; r = n: builtins.substring 0 5 (builtins.readFile (f + n)); in r \"/sub/sub.txt\" + \" \" + r \"/sub/deep/deep.txt\"")"
has "a dirty tree has no signature" "but it's dirty" "$(g --expr "(builtins.fetchGit { url = $top; publicKey = \"$key\"; }).narHash")"
signed="type = \"git\"; url = \"file://$top\"; rev = \"$(git -C $top log --format=%H --grep=signed --max-count=1 HEAD)\";"
hash=$(g --raw --expr "(builtins.fetchTree { $signed }).narHash" | tail -1)
has "a known hash is no signature" "signature verification" "$(g --expr "(builtins.fetchTree { $signed narHash = \"$hash\"; publicKey = \"$key\"; }).narHash")"
(cd $top/sub; git checkout -q . ; git -C deep checkout -q .; echo new > new; git add .; git commit -qm local; cd ..; git checkout -q .; git commit -qam local)
has "a submodule's commit that is not pushed" new "$(g --raw --expr "builtins.readFile (builtins.fetchGit { url = $top; submodules = true; } + \"/sub/new\")")"
git clone -q --depth 1 file://$top $tmp/shallow
eq "a shallow clone" "true null" "$($N flake prefetch --json git+file://$tmp/shallow 2>/dev/null | python3 -c 'import json, sys; l = json.load(sys.stdin)["locked"]; print(json.dumps(l.get("shallow")), json.dumps(l.get("revCount")))')"
sed -i 's/^version.*/&\nbroken/; s/^oid.*/oid sha256:0000/' $top/file.big; git -C $top commit -qam broken
has "a broken LFS pointer" "not a valid LFS pointer" "$(g --expr "(builtins.fetchGit { url = $top; lfs = true; }).narHash")"

# --- zstd: the bundled decoder, on a tarball of 200 lines ------------------------------------------------------------------
base64 -d > ../x.tar.zst <<< KLUv/WAAJzUDAJJEDxGgb0iux4xIVcdutdXwVPFiCgzWlLfbdLUXeyrB0UzKI/LH/Uw7Q+LumKak/M3H/PGBkJd3woP/0WChogwPIFAtuRm09l6kKfUXWNUgAzgYRgewAn2KA0p8CdwAJIApgPFU3g==
eq "a .tar.zst" "200 packed with zstd" "$($N eval --impure --raw --expr 'let l = builtins.filter builtins.isString (builtins.split "\n" (builtins.readFile (fetchTarball "file://'"$(realpath ..)"'/x.tar.zst" + "/a.txt"))); in "${toString (builtins.length l - 1)} ${builtins.head l}"' 2>../err)"
head -c 100 ../x.tar.zst > ../cut.tar.zst
has "a .tar.zst: truncated" "zstd" "$($N eval --impure --raw --expr 'fetchTarball "file://'"$(realpath ..)"'/cut.tar.zst"' 2>&1)"

# --- profile: commands for the PATH of a normal shell --------------------------------------------------------------------
bin=$NFCXX_NIX_STORE/bin
o=$($N profile add .#hello 2>&1); has "profile add: says where the commands are" "$bin" "$o"
h() { PATH=$bin:$PATH hello "$@" 2>&1; }
eq "profile: a command from outside" "hello a b  c \$x" "$(h a 'b  c' '$x')"
has "profile list" "hello" "$($N profile list 2>&1)"; has "profile add twice" "already added" "$($N profile add .#hello 2>&1)"
sed -i 's/hello \\"hello/&/; s/echo \\"hello \$/echo \\"HELLO $/' flake.nix; $N profile upgrade hello >/dev/null 2>../err; eq "profile upgrade" "HELLO x" "$(h x)"
$N profile rollback 2>/dev/null; eq "profile rollback" "hello x" "$(h x)"; $N profile rollback --to 2 2>/dev/null; eq "profile rollback --to" "HELLO x" "$(h x)"
has "profile history" "Version 2" "$($N profile history 2>&1)"
cat > ../p.nix <<'F'
let sh = name: args: script: derivation ({ inherit name; system = builtins.currentSystem; builder = "/bin/sh"; PATH = "/bin"; args = [ "-e" "-c" script ]; } // args);
  tool = name: file: text: sh name { inherit text; } "mkdir -p $out/bin $out/share/${name}; echo \"$text\" > $out/bin/${file}; chmod +x $out/bin/${file}";
in { a = tool "a-1" "prog" "#!/bin/sh\necho a"; b = tool "b-2" "prog" "#!/bin/sh\necho b"; sig = tool "sig" "sig" "#!/bin/sh\ntrap 'echo usr1; exit 5' USR1; echo up; while :; do sleep 0.1; done"; }
F
sed -i 's/\\n/\n/g' ../p.nix
$N profile add -f ../p.nix a 2>../err; eq "profile add -f" a "$($bin/prog)"
has "profile: a conflict" "have the file 'bin/prog'" "$($N profile add -f ../p.nix b 2>&1)"; eq "profile: a conflict changes nothing" a "$($bin/prog)"
$N profile add -f ../p.nix b --priority 4 2>../err; eq "profile: priority" b "$($bin/prog)"
$N profile add -f ../p.nix sig 2>../err; $bin/sig > ../sig & p=$!
for i in 1 2 3 4 5 6 7 8 9 10 11 12 13 14 15 16 17 18 19 20; do [ -s ../sig ] && break; sleep 0.1; done
kill -USR1 $p; wait $p; eq "profile: signals and the exit code" "5 up usr1" "$? $(echo $(cat ../sig))"
$bin/sig > ../sig2 & p=$!
for i in 1 2 3 4 5 6 7 8 9 10 11 12 13 14 15 16 17 18 19 20; do [ -s ../sig2 ] && break; sleep 0.1; done
c=$(pgrep -P $p); kill -9 $p; wait $p 2>/dev/null; sleep 0.3; [ -n "$c" ] && [[ $(ps -o stat= -p $c) =~ ^Z?$|^Z ]] && ok "profile: a killed command leaves nothing" || bad "profile: a killed command leaves nothing" "$c"
echo mine > $bin/keep; $N profile remove sig a b 2>/dev/null; eq "profile remove" "hello keep" "$(echo $(ls $bin))"
$N store gc >/dev/null 2>&1; eq "profile: kept by gc" "HELLO x" "$(h x)"
$N profile wipe-history 2>/dev/null; eq "profile wipe-history" 1 "$(ls $NFCXX_NIX_STORE/nix/var/nix/profiles | grep -c -- -link)"

# --- the garbage collector ---------------------------------------------------------------------------------------------
cd $tmp; rm -f result result-dev; b dep >/dev/null; kept=$(readlink result); lost=$($N build -f b.nix file --no-link --print-out-paths)
$N store gc > gc.out 2>&1
[ -e "$kept" ] && [ ! -e "$NFCXX_NIX_STORE$lost" ] && ok "gc" || bad "gc" "$(cat gc.out)"
eq "build after gc" BIG "$(out file)"

# --- one store for several processes, stock Nix's too -------------------------------------------------------------------
cat > s.nix <<'F'
n: let sh = name: script: derivation { inherit name; system = builtins.currentSystem; builder = "/bin/sh"; PATH = "/bin"; args = [ "-e" "-c" script ]; };
  dep = sh "dep${n}" "echo ${n} > $out"; in {
  same = sh "same${n}" "sleep 1; echo ${n} > $out";
  long = sh "long${n}" "read x < ${dep}; sleep 3; read x < ${dep}; echo $x > $out"; }
F
# commands at the same time that write one lock file, one profile and one result link
for k in path git; do
  mkdir -p many-$k/dep; echo '{ outputs = _: { v = 1; }; }' > many-$k/dep/flake.nix
  cat > many-$k/flake.nix <<'F'
{ inputs.dep.url = "path:./dep"; outputs = { self, dep }: { packages.x = builtins.listToAttrs (map (i: { name = "p${toString i}"; value = derivation {
  name = "p${toString i}"; system = builtins.currentSystem or "x86_64-linux"; builder = "/bin/sh"; PATH = "/bin"; args = [ "-c" "mkdir -p $out/bin; echo > $out/bin/p${toString i}; chmod +x $out/bin/p${toString i}" ]; }; }) [ 1 2 3 4 5 6 7 8 ]); }; }
F
  [ $k = path ] || (cd many-$k; git init -q; git add .; git commit -qm a)
  js=(); for i in 1 2 3 4 5 6 7 8; do $N eval ./many-$k#inputs.dep.v > m$i 2> me$i & js+=($!); done; wait "${js[@]}"
  eq "at once: lock file, $k" "11111111 0" "$(cat m? | tr -d '\n') $(cat me? | grep -c error)"
done
js=(); for i in 1 2 3 4 5 6 7 8; do ($N profile add --impure ./many-git#packages.x.p$i; $N build --impure -o m.link ./many-git#packages.x.p$i) > m$i 2>&1 & js+=($!); done; wait "${js[@]}"
eq "at once: profile and result link" "8 0 yes" "$(ls $NFCXX_NIX_STORE/bin | grep -c '^p[1-8]$') $(cat m? | grep -c error) $([ -e m.link ] && echo yes)"
st=$NFCXX_NIX_STORE/nix; ours() { $N build --no-link --print-out-paths --impure --expr "(import $tmp/s.nix \"$1\").$2" 2>&1; }
# Nix's lock of a path: we wait for it, also when its holder deletes the file as Nix does
p=$($N eval --raw --impure --expr "(import $tmp/s.nix \"a\").same.outPath"); l=$NFCXX_NIX_STORE$p.lock
(exec 9<>$l; flock 9; touch held; sleep 2; touch freed; rm $l; printf d >&9) & until [ -e held ]; do sleep 0.05; done
ours a same > same.out; [ -e freed ] && ok "waits for Nix's lock" || bad "waits for Nix's lock" "$(cat same.out)"
[ -z "$(ls $st/store | grep 'lock$')" ] && ok "no lock is left" || bad "no lock is left" "$(ls $st/store | grep 'lock$')"
wait
# what a Nix process lists as in use, its unfinished files, and what it left
a=$($N store add-file s.nix); b=$($N store add-file b.nix); h=0123456789abcdfghijklmnpqrsvwxyz; mkdir -p $st/var/nix/builds/nix-1-2 $st/store/tmp-1-2 $st/store/tmp-3-4
printf '%s\0' "$a" "/nix/store/$h-x" > $st/var/nix/temproots/1; printf '%s\0' "$b" > $st/var/nix/temproots/2; touch $st/store/$h-x.lock $st/store/${h/01/10}-y.lock
flock $st/var/nix/temproots/1 flock $st/store/tmp-1-2 $N store gc > gc.out 2>&1
eq "gc and stock Nix's processes" "kept kept kept kept gone gone gone gone" "$(for f in store/${a##*/} store/$h-x.lock store/tmp-1-2 var/nix/builds/nix-1-2 store/${b##*/} store/${h/01/10}-y.lock store/tmp-3-4 var/nix/temproots/2; do [ -e $st/$f ] && echo kept || echo gone; done | xargs)"
rm -r $st/var/nix/temproots/1 $st/var/nix/builds/nix-1-2 $st/store/tmp-1-2
if command -v nix >/dev/null; then   # its daemon
  X="nix --extra-experimental-features nix-command"; export NIX_DAEMON_SOCKET_PATH=$tmp/sock
  (export NIX_REMOTE="local?root=$NFCXX_NIX_STORE" NIX_CONFIG="$NIX_CONFIG
build-users-group ="; exec $X daemon > daemon.log 2>&1) & daemon=$!
  until [ -S sock ] || ! kill -0 $daemon; do sleep 0.1; done
  theirs() { $X build --store "unix://$NIX_DAEMON_SOCKET_PATH" --no-link --print-out-paths --impure --expr "(import $tmp/s.nix \"$1\").$2" 2>&1; }
  js=(); for i in 1 2 3 4; do ours $i same > o$i & js+=($!); theirs $i same > t$i & js+=($!); done; wait "${js[@]}"
  eq "daemon: the same path at once" "$(for i in 1 2 3 4; do tail -n1 o$i; done)" "$(for i in 1 2 3 4; do tail -n1 t$i; done)"
  eq "daemon: built by one of the two" 1111 "$(for i in 1 2 3 4; do cat o$i t$i | grep -c "^building" | tr -d '\n'; done)"
  theirs g long > t & j=$!; until grep -q "building.*long" t; do sleep 0.1; done; sleep 0.5; $N store gc > gc.out 2>&1; wait $j
  has "daemon: our gc during its build" "-longg" "$(tail -n1 t)"
  ours h long > o & j=$!; until grep -q "building.*long" o; do sleep 0.1; done; $X store gc --store "unix://$NIX_DAEMON_SOCKET_PATH" > gc.out 2>&1; wait $j
  has "daemon: its gc during our build" "-longh" "$(tail -n1 o)"
  kill $daemon; unset NIX_DAEMON_SOCKET_PATH
  eq "daemon: the store is whole" 0 "$($X store verify --all --no-trust --store "local?root=$NFCXX_NIX_STORE" > verify 2>&1; echo $?)"
fi

# --- an ordinary user --------------------------------------------------------------------------------------------------
if [ "$(id -u)" = 0 ] && command -v setpriv >/dev/null; then
  u=$tmp/user; mkdir $u; cp $N b.nix $u/; chown -R 65534:65534 $u; chmod 755 $tmp
  o=$(cd $u && setpriv --reuid 65534 --regid 65534 --clear-groups env -u NFCXX_NIX_STORE HOME=$u ./nfcnix build -f b.nix multi -L 2>&1)
  if [[ $o == *"user namespace"* ]]; then echo "SKIP unprivileged user: $o"
  else has "unprivileged user" "multi> built" "$o"; has "unprivileged user: the default store" "$u/.local/share/nfcxx/nix/nix/store/" "$(readlink $u/result)"; fi
fi

# --- online ------------------------------------------------------------------------------------------------------------
unset NIX_CONFIG
channel=https://channels.nixos.org/nixos-unstable/nixexprs.tar.xz
if [ -n "${NIX_TEST_OFFLINE:-}" ] || ! curl -sfI -m 20 https://cache.nixos.org/nix-cache-info >/dev/null || ! curl -sfLI -m 20 $channel >/dev/null; then
  echo "SKIP the online cases (no network)"
else
  mkdir on; cd on
  cat > flake.nix <<F
{ inputs.nixpkgs.url = "$channel"; inputs.utils.url = "github:numtide/flake-utils";
  outputs = { self, nixpkgs, utils }: utils.lib.eachDefaultSystem (system: let p = nixpkgs.legacyPackages.\${system}; in {
    packages.default = p.runCommand "t" { nativeBuildInputs = [ p.jq ]; } "echo '{\"a\":1}' | jq .a > \$out";
    devShells.default = p.mkShell { packages = [ p.jq ]; }; }); }
F
  $N flake lock 2>err; has "online: lock" '"rev"' "$(cat flake.lock 2>/dev/null || cat err)"
  # independent work on one store, at the same time
  o=$tmp/online; mkdir $o
  drvs="with import (fetchTarball \"$channel\") { }; lib.concatMapStringsSep \"\n\" (p: p.drvPath) [ hello python3 firefox ghc rustc gnome-shell pkgsCross.aarch64-multiplatform.hello pkgsStatic.jq ]"
  have=$(command -v nix)
  X="nix --extra-experimental-features nix-command --extra-experimental-features flakes"
  ($N run "$channel#hello" 2>&1 | tail -1 > $o/hello; $N build "$channel#hello" --no-link --rebuild > $o/rebuild 2>&1; echo rc $? >> $o/rebuild) &
  ($N build -L -o $o/result > $o/build 2>&1; $N develop -c jq --version > $o/jq 2>&1) &
  ($N eval --impure --raw --expr "$drvs" > $o/drvs 2>$o/drvserr) &
  [ -z "$have" ] || (env -u NFCXX_NIX_STORE NIX_CONFIG="flake-registry = " $X eval --impure --raw --expr "$drvs" > $o/stock 2>$o/stockerr) &
  wait
  eq "online: run" "Hello, world!" "$(cat $o/hello)"; eq "online: build" 1 "$(cat "$(readlink $o/result)" 2>/dev/null || cat $o/build)"
  has "online: develop" "jq-" "$(cat $o/jq)"; has "online: rebuild is the cache's copy" "rc 0" "$(cat $o/rebuild)"
  if [ -n "$have" ]; then
    export NIX_CONFIG="flake-registry = "
    eq "stock: nixpkgs' derivations" "$(cat $o/stock)" "$(cat $o/drvs)"
    cd ../f; for c in "flake show --json" "eval --json .#info" "derivation show .#hello"; do eq "stock: $c" "$($X $c 2>/dev/null)" "$($N $c 2>/dev/null)"; done
    cp flake.lock ../lock2; git rm -q --cached flake.lock; rm flake.lock; $X flake lock 2>/dev/null; cp flake.lock ../lock.stock; rm flake.lock; $N flake lock 2>/dev/null
    eq "stock: lock file" "$(cat ../lock.stock)" "$(cat flake.lock)"
    eq "stock: verifies our store" 0 "$($X store verify --all --no-trust --store "local?root=$NFCXX_NIX_STORE" >../verify 2>&1; echo $?)"
  fi
fi
exit $fail
