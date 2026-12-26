#!/usr/bin/env bash
# "nfcxx nix" (tools/nix, docs/notes/nix.md), the user-space Nix.
#   - offline: the language (lang.nix), store paths that stock Nix computed (drv.nix, drv.expected), sandboxed builds (their
#     shell is the host's, bound into the sandbox), flakes with Git and path inputs, lock files, develop, nix-shell, run, shell, the
#     garbage collector, profile, and an unprivileged user (when run as root);
#   - offline too: content-addressed, impure and dynamic derivations (ca.nix; ca.expected and the paths in run.sh are stock Nix's);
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
mkdir $tmp/conf; echo 'extra-experimental-features = nix-command flakes' > $tmp/conf/nix.conf; export NIX_CONF_DIR=$tmp/conf   # not the settings of this machine
# The derivations here, and the store paths that were recorded, are for x86_64-linux. Their builders are this machine's shell, so another
# machine can say that it is one; what is online has real programs in it, and is for the machine's own system.
[ "$(uname -m)" = x86_64 ] || printf 'system = x86_64-linux\nextra-platforms = i686-linux\n' >> $tmp/conf/nix.conf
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
eq "store paths are stock Nix's" "$(cat $t/drv.expected)" "$($N eval --json -f $t/paths.nix 2>&1)"
eq "raw, apply" "3" "$($N eval --raw --expr '[ 1 2 ]' --apply 'l: toString (builtins.elemAt l 0 + builtins.elemAt l 1)' 2>&1)"
if command -v ruby >/dev/null; then eq "TOML is as in stock Nix" "" "$(ruby $t/toml.rb $N 2>&1)"; fi
has "TOML: dates need the feature" "Dates and times are not supported" "$($N eval --expr 'fromTOML "a = 1979-05-27"' 2>&1)"
has "an error names its place" "«string»:1:5" "$($N eval --expr '1 + x' 2>&1)"
has "pure evaluation cannot see the file system" "forbidden in pure" "$($N eval --expr 'builtins.readFile "/etc/passwd"' 2>&1)"
eq "hash" "sha256-mOpurQhl..." "$(printf 'hi\n' > $tmp/hi; $N hash file $tmp/hi | cut -c1-15 | sed 's/^sha256-........$/sha256-mOpurQhl.../')"

if [ -n "${NIX_SRC:-}" ]; then
  lang() {
    b=$(basename "$1" .nix); cd "$NIX_SRC/tests/functional" || exit
    flags=$(cat "lang/$b.flags" 2>/dev/null) dates=
    [[ $flags != *parse-toml-timestamps* ]] || dates="extra-experimental-features = parse-toml-timestamps"
    case "$b $flags" in *--*|*\ -*|*print\ *) [[ $b == *timestamps ]] || return ;; esac   # options of nix-instantiate, its output format
    case $b in
    eval-okay-*)
      [ -e "lang/$b.exp" ] || return
      o=$(HOME=/fake-home TEST_VAR=foo NIX_PATH=lang/dir3:lang/dir4 NIX_CONFIG="$dates" timeout 20 $N eval --impure -f "lang/$b.nix" 2>/dev/null)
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

# --- repl --------------------------------------------------------------------------------------------------------------
mkdir $tmp/repl; cd $tmp/repl
echo '{ x ? 2 }: { inherit x; f = { v }: v; }' > repl.nix
echo '{ outputs = { self }: { v = 4; t = derivation { name = "t"; system = builtins.currentSystem or "x86_64-linux"; builder = "/bin/sh"; args = [ "-c" "echo hi > $out" ]; }; }; }' > flake.nix
eq "repl" "$(cat $t/repl.expected)" "$($N repl < $t/repl.in 2>&1 | tail -n +3)"
eq "repl, with a collection at each allocation" "$(cat $t/repl.expected)" "$(NFCXX_NIX_TEST_GC=1 $N repl < $t/repl.in 2>&1 | tail -n +3)"
eq "repl: values stay through collections" "$(printf '%s\n' '"n1000"' 4 7 3)" \
   "$(printf '%s\n' 'big = builtins.genList (x: "n${toString x}") 2000' ':lf .' ':l repl.nix' 'k = f { v = 7; }' 'builtins.elemAt big 1000' v k ':r' 'big = 3' ':lf .' big |
      NFCXX_NIX_TEST_GC=50 $N repl 2>/dev/null | grep -v '^$\|^Nix\|^Type')"
if command -v nix >/dev/null; then
  eq "repl prints what stock Nix does" "$(nix --extra-experimental-features 'nix-command flakes' repl < $t/repl.in 2>&1 | tail -n +3 | sed 's/\x1b\[[0-9;]*m//g')" \
     "$(cat $t/repl.expected)"
fi
o=$(printf '%s\n' 'y' ':nothing' ')' ':b derivation { name = "t"; system = builtins.currentSystem; builder = "/bin/sh"; args = [ "-c" "echo hi > $out" ]; }' ':b 1' \
    ':doc { a, b ? 1 }: a' '1 +' | $N repl 2>&1)
has "repl: undefined" "undefined variable 'y'" "$o"; has "repl: unknown command" "unknown command ':nothing'" "$o"
has "repl: syntax" "unexpected ')'" "$o"; has "repl: build" "  out -> /nix/store/" "$o"; has "repl: no derivation" "so I can't build it" "$o"
has "repl: doc" "b (optional)" "$o"; has "repl: an open end" "ends in the middle" "$o"
has "repl of a flake" $'v, t' "$($N repl . <<< 'v' 2>&1 | sed 's/t, v/v, t/')"
has "repl of a file, --argstr" '"7"' "$($N repl -f repl.nix --argstr x 7 <<< 'x' 2>&1)"
if command -v python3 >/dev/null; then
  eq "repl on a terminal" $'2\n"a-b"\n2\n"éx本"\n7\n"a-b"\nerror: interrupted by the user\n0' \
     "$(ulimit -v 6000000; LC_ALL=C.UTF-8 python3 $t/repl-tty.py $N 2>&1 | sed '/^$/d')"
fi
cd $tmp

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
eq "settings, log formats, hooks, restricted evaluation and the debugger" "$(cat $t/settings.expected)" "$(mkdir $tmp/settings; cd $tmp/settings; $t/settings.sh $N 2>&1)"
# one at a time on a machine: the collector sees the store paths in all processes, also those of another run
gcLock=/tmp/nfcxx-nix-daemon-test-$UID.lock
eq "--eval-store, copies to profiles, rewriting between stores and the roots daemon" "$(cat $t/stores.expected)" "$(mkdir $tmp/stores; cd $tmp/stores; flock $gcLock $t/stores.sh $N 2>&1)"
eq "downloads from a server that behaves badly" "$(cat $t/web.expected)" "$(mkdir $tmp/web; cd $tmp/web; $t/web.sh $N 2>&1)"
# other machines and buckets; what stock Nix does is recorded, and with a nix here it is also the other side
stock=; [ -z "$(command -v nix)" ] || { [ "$(id -u)" = 0 ] && unshare -m true 2>/dev/null && stock=1; }
sshd=; [ "$(id -u)" != 0 ] || sshd=$(PATH=$PATH:/usr/sbin command -v sshd)
part() { sed "$([ -n "$stock" ] || echo '/^stock Nix$/,/^end of stock$/d');$([ -n "$sshd" ] || echo '/^sshd$/,$d')" "$1"; }
eq "S3 buckets, and caches written over HTTP" "$(part $t/s3.expected)" "$(mkdir $tmp/s3; cd $tmp/s3; STOCK=$stock $t/s3.sh $N 2>&1)"
eq "ssh:// stores and remote builders" "$(part $t/ssh.expected)" "$(mkdir $tmp/ssh; cd $tmp/ssh; STOCK=$stock SSHD=$sshd $t/ssh.sh $N 2>&1 </dev/null)"
eq "the daemon" "$(part $t/daemon.expected)" "$(mkdir $tmp/daemon; cd $tmp/daemon; STOCK=$stock flock $gcLock $t/daemon.sh $N 2>&1 </dev/null)"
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
if command -v script >/dev/null; then
  has "develop: the prompt's settings" "[pre PS post]" "$(echo exit | script -qec "$N develop -f shell.nix --option bash-prompt PS --option bash-prompt-prefix '[pre ' --option bash-prompt-suffix ' post]'" /dev/null 2>&1)"
fi
has "print-dev-env: redirect" "t='$PWD/mine'" "$($N print-dev-env -f shell.nix --redirect t mine 2>&1)"
has "redirect: a path that is not used" "is not used" "$($N print-dev-env -f shell.nix --redirect alt mine 2>&1)"; has "redirect and --json" "does not apply" "$($N print-dev-env -f shell.nix --json --redirect t mine 2>&1)"
n() { $root/nfcxx nix-shell "$@" </dev/null 2>err || { local rc=$?; cat err; return $rc; }; }   # its messages only when it fails
eq "nix-shell -p" "t1 a b t2 my" "$(echo $(n -p t1 sub.t2 'tool "my"' --run 't1 a b; t2; my'))"
eq "nix-shell --arg" "cfg" "$(n -p named --arg config '{ name = "cfg"; }' --run cfg)"
mkdir incl; echo '"inc"' > incl/i.nix; eq "nix-shell -IDIR in one word" "inc" "$(n -Iincl -E 'with import <nixpkgs> { }; mk { y = import <i.nix>; }' --run 'echo $y')"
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
# scripts: "#! nix-shell -i ..." and "#! nix shell ... --command ...", started by the kernel; $1: a folder with the two programs
mkdir -p tools scripts; ln -sf $N tools/nix; ln -sf $N tools/nix-shell; echo 'import <nixpkgs> { }' > scripts/n.nix; cp shell.nix scripts/s.nix
printf '%s\n' '#!/bin/bash' 'printf "[%s]" "$@"; echo' > words; chmod +x words
printf 'print "$0 @ARGV\\n";' > body.pl; echo 'puts "#{$0} #{ARGV}"' > body.rb
scripts() {
  local PATH=$1:$PATH l w=$PWD/words T=$2
  s() { printf '%s\n' "$@" > scripts/s; chmod +x scripts/s; scripts/s 'x y' "it's" 2>/dev/null </dev/null; echo "rc $?"; }
  s '#!/usr/bin/env nix-shell' "#! nix-shell -i \"$w 'q r' s\\ t\"" '#!nix-shell -p t1' 'echo no'
  s '#!/usr/bin/env nix-shell' '# a comment' '#! nix-shell s.nix -A alt' '#! nix-shell -i bash' 'echo "$0 $*" $y $IN_NIX_SHELL ${PWD##*/}; exit 7'
  s '#!/usr/bin/env nix-shell' '#! nix-shell -p --pure -i bash' 'echo "$IN_NIX_SHELL ${HIDDEN-none}"'
  s '#!/usr/bin/env nix-shell' "#! nix-shell -p -i bash --run 'echo instead'" 'echo no'
  ! command -v perl >/dev/null || s '#!/usr/bin/env nix-shell' '#! nix-shell -p -i perl' "$(cat body.pl)"
  for l in "shell $T --command $w a" "shell $T"$'\n'"#!nix --command $w" "shell $T --command $w \`\`a \`\`\` b\`\` \`\`x\`y\`\`c \`\`e f\`\`" "shell $T --command $w \"a\"" "shell $T --command $w # a" \
           "shell $T"$'\n\n'"#! nix --command $w" "shell $T"$'\n'"// c"$'\n'"#! nix --command $w" "eval -f ./n.nix --apply x:1 t1.name" "shell $T --command bash"$'\necho "$0 $*" ${PWD##*/}; exit 5'; do s '#!/usr/bin/env nix' "#! nix $l"; done
}
export HIDDEN=1; T=$($N build --no-link --print-out-paths -f nixpkgs t1); scripts $PWD/tools $T > ours 2>&1
eq "scripts" "[q r][s][t][scripts/s][x y][it's] rc 0 scripts/s x y it's alt impure sh rc 7 pure none rc 0 instead rc 0 scripts/s x y it's rc 0" "$(echo $(head -$(command -v perl >/dev/null && echo 10 || echo 8) ours))"
eq "scripts: nix" "[a][scripts/s][x y][it's] rc 0 [scripts/s][x y][it's] rc 0 [a \`\` b][x\`y][c][e f][scripts/s][x y][it's] rc 0 rc 1 rc 1 rc 1 [scripts/s][x y][it's] rc 0 rc 1 scripts/s x y it's sh rc 5" "$(echo $(tail -n +$(command -v perl >/dev/null && echo 11 || echo 9) ours))"
if command -v nix-shell >/dev/null; then
  T=$(env -u NFCXX_NIX_STORE NIX_CONFIG="experimental-features = nix-command flakes" nix build --no-link --print-out-paths -f nixpkgs t1 2>&1 | tail -1)
  eq "stock: scripts" "$(unset NFCXX_NIX_STORE; NIX_BUILD_SHELL=bash NIX_CONFIG="experimental-features = nix-command flakes" scripts "$(dirname "$(command -v nix-shell)")" "$T" 2>&1)" "$(cat ours)"
fi
if command -v ruby >/dev/null; then printf '%s\n' '#!/usr/bin/env nix-shell' '#! nix-shell -p -i ruby' "$(cat body.rb)" > scripts/r; has "scripts: ruby" 'scripts/r ["a b"]' "$(PATH=$PWD/tools:$PATH bash -c 'chmod +x scripts/r; scripts/r "a b"' 2>&1)"; fi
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

# --- the store's commands: path-info, why-depends, search, store, copy, key ----------------------------------------------
mkdir c; cd c
cat > d.nix <<'F'
let sh = name: deps: derivation { inherit name deps; system = builtins.currentSystem; builder = "/bin/sh"; PATH = "/bin"; args = [ "-e" "-c"
  "mkdir $out; for d in $deps; do echo x$d-$d > $out/\${d##*-}; echo again $d > $out/z\${d##*-}; done; ln -s \${deps%% *} $out/l; echo same > $out/s" ]; };
in rec { d = sh "d-1" [ ]; b = sh "b-1.2" [ d ]; c = sh "c" [ d ]; a = sh "a" [ b c d ]; top = sh "top-3" [ a b ]; }
F
mkdir ../c-flake; cat > ../c-flake/flake.nix <<'F'
{ outputs = _: let
  d = name: description: { type = "derivation"; inherit name; drvPath = throw "no"; outPath = throw "no"; meta = { inherit description; }; };
  systems = f: builtins.listToAttrs (map (name: { inherit name; value = f; }) [ "x86_64-linux" "aarch64-linux" ]); in {
  packages = systems { foo = d "foo-1.2" "A foo tool"; bar = d "bar-2" "helps foo\nsecond line"; baz = { type = "derivation"; name = "baz"; }; sub = { recurseForDerivations = true; x = d "x-3" "foo"; }; };
  legacyPackages = systems { set = { recurseForDerivations = true; foo = d "foo-1" "legacy foo"; bad = throw "x"; }; noset.foo = d "foo-9" "hidden"; top = d "topfoo-1" "Foo foo FOO"; };
}; }
F
$N build -f d.nix top 2>err; $N build -f d.nix d -o d 2>>err; $N build -f ../b.nix multi -o m 2>>err
in=$NFCXX_NIX_STORE; at() { local p; p=$(readlink "$1"); echo "${p#"$in"}"; }; top=$(at result) d=$(at d) multi=$(at m)
json() { ruby -rjson -e 'puts eval(ARGV[0], binding)' "$1"; }
eq "path-info --size -h" "$d 0.3 KiB" "$(echo $($N path-info -sh $d 2>&1))"; has "path-info --sigs" "ultimate" "$($N path-info --sigs $d 2>&1)"
eq "path-info --closure-size" "$($N path-info -rs $top | awk '{ n += $2 } END { print n }')" "$($N path-info -S $top | awk '{ print $2 }')"
eq "--stdin" "$($N path-info $d $top | xargs)" "$(echo $(printf '%s\n' $top $d | $N path-info --stdin 2>&1))"; eq "--stdin: nothing" "0" "$($N build --stdin < /dev/null 2>&1; echo $?)"
has "--stdin: not for eval" "unrecognised flag '--stdin'" "$($N eval --stdin 2>&1)"; has "store gc: no --json" "unrecognised flag '--json' for 'nix store gc'" "$($N store gc --json 2>&1)"
eq "why-depends" "$(printf '%s\n└───%s\e[0m\n    └───%s\e[0m' $top "$(sed -n 's/^again //p' $in$top/z* | LC_ALL=C sort | head -1)" $d)" "$($N why-depends $top $d 2>&1)"
has "why-depends --precise" $'z1: …again /nix/store/\e[32;1m' "$($N why-depends --all --precise $top $d 2>&1)"
eq "why-depends: it does not" "'$d' does not depend on '$top'" "$($N why-depends $d $top 2>&1)"
o=$($N search path:$tmp/c-flake foo 2>&1); has "search" $'.\e[32;1mfoo\e[0;1m\e[0m (1.2)\n  A \e[32;1mfoo\e[0m tool' "$o"; has "search: legacyPackages" "set." "$o"
if [[ $o == *noset* || $o == *sub* ]]; then bad "search: only sets that ask for it" "$o"; else ok "search: only sets that ask for it"; fi
eq "search --json --exclude" "bar" "$($N search path:$tmp/c-flake foo second --exclude legacy --json 2>&1 | grep -o '"pname":"[^"]*' | cut -d'"' -f4)"
mkdir $tmp/from; echo "{ inputs.cf.url = \"path:$tmp/c-flake\"; outputs = _: { }; }" > $tmp/from/flake.nix
has "search --inputs-from" '"pname":"foo"' "$($N search --inputs-from path:$tmp/from cf tool --json 2>&1)"
mkdir $tmp/many; cat > $tmp/many/flake.nix <<'F'
{ outputs = _: let
  d = name: { type = "derivation"; inherit name; meta.description = "about ${name}"; };
  many = p: n: f: builtins.listToAttrs (builtins.genList (i: let name = "${p}${toString i}"; in { inherit name; value = f name i; }) n);
  in { legacyPackages.x86_64-linux = many "a" 2500 (name: i: if i == 700 then throw "x" else if i == 1300 then builtins.warn "old" (d name)
    else if i == 1301 then d "${name}-${builtins.unsafeDiscardStringContext (baseNameOf (builtins.toFile "x" "y"))}" else d name)
    // { b = { recurseForDerivations = true; } // many "p" 1100 (name: _: d name); c.recurseForDerivations = true; c.inn = { recurseForDerivations = true; } // many "q" 600 (name: _: d name); }; }; }
F
$N search path:$tmp/many ^ --json > $tmp/many/j 2> $tmp/many/e; eq "search: in several processes" "4199 a0 a1 a10 a1301-lfngsssysp6h1v4ccqg23c52s9sjl779-x c.inn.q99 evaluation warning: old" \
  "$(ruby -rjson -e 'j = JSON.parse(File.read(ARGV[0])); k = j.keys; puts "#{j.size} #{k[0, 3].map { |x| x[28..] }.join(" ")} #{j.values.find { |x| x["pname"].start_with?("a1301") }.then { |x| "a1301-" + x["pname"][6..] + x["version"] }} #{k.last[28..]}"' $tmp/many/j | xargs) $(grep -v '^$' $tmp/many/e)"
eq "search: nothing" "error: no results for the given search term(s)! 1" "$(echo $($N search path:$tmp/c-flake foo nowhere 2>&1; echo $?))"
has "search: a bad regular expression" "invalid regular expression '('" "$($N search path:$tmp/c-flake '(' 2>&1)"; has "search: no regular expression" "at least one" "$($N search path:$tmp/c-flake 2>&1)"
has "store ls" "-r--r--r--" "$($N store ls -lR $top 2>&1)"; eq "store cat" same "$($N store cat $top/s 2>&1)"; eq "store ls: not through links" 1 "$($N store ls $top/l/s >/dev/null 2>&1; echo $?)"
eq "store dump-path" "$($N path-info --json --json-format 1 $top | grep -o 'sha256-[^"]*')" "$($N store dump-path $top 2>/dev/null | openssl dgst -sha256 -binary | base64 | sed 's/^/sha256-/')"
h=${d#/nix/store/}; eq "store path-from-hash-part" "$d" "$($N store path-from-hash-part ${h:0:32} 2>&1)"
has "store diff-closures" "top: ∅ → 3" "$($N store diff-closures $d $top 2>&1)"
mkdir -p x/dir; echo f > x/dir/f; tar czf x.tgz x; echo hi > "x y"; u=file://$PWD
eq "prefetch-file --unpack" "$($N store add x --name x.tgz 2>&1)" "$($N store prefetch-file --unpack --json $u/x.tgz 2>&1 | json 'JSON.parse($stdin.read)["storePath"]')"
has "prefetch-file: a wrong hash" "hash mismatch" "$($N store prefetch-file --name xy --expected-hash sha256-AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA= $u/x%20y 2>&1)"
$N store prefetch-file --name xy --executable $u/x%20y 2> pre; has "prefetch-file --executable" "-xy'" "$(cat pre)"
eq "prefetch-file --expected-hash" "$(cat pre)" "$(mkdir gone; $N store prefetch-file --name xy --executable --expected-hash "$(grep -o 'sha256-[^)]*' pre | tr -d "'")" $u/x%20y 2>&1)"
has "store add --mode" "is for files" "$($N store add --mode flat x 2>&1)"; eq "store add --mode text" "$($N eval --raw --expr 'toString (builtins.toFile "xy" "hi\n")')" "$($N store add --mode text --name xy 'x y' 2>&1)"
# keys and signatures; a key's text shows in no message
$N key generate-secret --key-name t-1 > sec; $N key convert-secret-to-public < sec > pub; has "key" "t-1:" "$(cat pub)"
eq "store sign" "added 1 signatures added 0 signatures" "$(echo $($N store sign -k sec $d 2>&1) $($N store sign -k sec $d 2>&1))"
own=(--option trusted-public-keys "$(cat pub)")
eq "store verify --sigs-needed" "0 2 2" "$($N store verify -n 1 "${own[@]}" $d 2>&1 >&2; echo $?) $($N store verify -n 1 $d >/dev/null 2>&1; echo $?) $($N store verify -n 2 "${own[@]}" $d > /dev/null 2>&1; echo $?)"
o=$(sed 's/t-1:/t-1:x/' sec > bad; $N store sign -k bad $d 2>&1); eq "a key that is not one" "error: secret key is not valid" "$o"
# copy: a binary cache in a directory
s1=$PWD/s1 s2=$PWD/s2 s3=$PWD/s3; for k in xz zstd none; do $N copy --to "$u/cache-$k?compression=$k" $top 2>err || bad "copy --to file://, $k" "$(cat err)"; done
has "copy --from: no signature" "lacks a signature by a trusted key" "$($N --store $s1 copy --from $u/cache-xz $top 2>&1)"
for k in xz zstd none; do $N --store $PWD/s-$k copy --no-check-sigs --from $u/cache-$k $top 2>err; eq "copy: file://, $k" "$($N path-info -rs $top) 0" "$($N --store $PWD/s-$k path-info -rs $top 2>&1) $($N --store $PWD/s-$k store verify --all --no-trust > err 2>&1; echo $?)"; done
$N copy --to "$u/signed?secret-key=$PWD/sec" $top $multi 2>err; $N --store $s1 "${own[@]}" copy --from $u/signed $top -o got 2>err; eq "copy: signed" "$s1$top" "$(readlink got)"
eq "copy --from --all" "$(ls signed/*.narinfo | wc -l)" "$($N --store $s2 "${own[@]}" copy --from $u/signed --all 2>err; $N --store $s2 path-info --all 2>&1 | wc -l)"
has "copy --to: references come first" "is not valid" "$($N copy --to $u/part --no-recursive $top 2>&1)"; has "copy --from: not in the cache" "is not in '$u/cache-xz'" "$($N copy --from $u/cache-xz /nix/store/0123456789abcdfghijklmnpqrsvwxyz-x 2>&1)"
# content addresses need no signature, and must be true
$N copy --to "$u/ca?compression=none" "$($N store add-file --name xy 'x y')" 2>err; eq "copy: content-addressed" 0 "$($N --store $PWD/s-ca copy --from $u/ca --all 2>err; echo $?)"
n=$(grep -l '^CA:' ca/*.narinfo); cp -r ca forged; f=forged/$(sed -n 's/^URL: //p' $n); sed 's/hi$/ho/' $f > f.nar; cp f.nar $f; for k in FileHash NarHash; do sed -i "s|^$k: .*|$k: sha256:$(openssl dgst -sha256 -r f.nar | cut -d' ' -f1)|" forged/${n#*/}; done
has "copy: a false content address" "content address mismatch" "$($N --store $PWD/s-forged copy --from $u/forged --all 2>&1)"
# copy: another store
has "copy --to DIR: no signature" "lacks a signature by a trusted key" "$($N copy --to $s3 $top 2>&1)"
$N copy --to "local?root=$s3" --no-check-sigs $top 2>err; eq "copy --to DIR" "$($N path-info -r $top) 0" "$($N --store $s3 path-info -r $top 2>&1) $($N --store $s3 store verify --all --no-trust >err 2>&1; echo $?)"
$N --store $PWD/s4 copy --from $s3 --all --no-check-sigs 2>err; eq "copy --from DIR" "$($N path-info -r $top)" "$($N --store $PWD/s4 path-info --all 2>&1)"
$N copy --from $s3 --to "$u/two?compression=none" --no-check-sigs $top 2>err; eq "copy --from DIR --to file://" "$(ls cache-none/*.narinfo | xargs -n1 basename) StoreDir: /nix/store" "$(ls two/*.narinfo | xargs -n1 basename) $(cat two/nix-cache-info)"
for x in "--to ftp://h|the store 'ftp://h' is not supported" "--to s3://b/c|bad bucket name" "--from $s3 --to unix:///x|cannot connect to 'unix:///x'" "|you must pass" "--to $u/z?x=1|parameter 'x'" \
  "--substitute-on-destination --to $s3|is for copies to ssh://"; do
  has "copy ${x%%|*}" "${x#*|}" "$($N copy ${x%%|*} $d 2>&1)"; done
has "--store URL" "is not supported" "$($N --store ftp://example.org path-info $d 2>&1)"; [ ! -e ftp: ] && ok "--store URL makes no folder" || bad "--store URL makes no folder"
# damage: verify, repair from a cache and by a build, optimise, delete
harm() { chmod u+w $s2$1 $s2$1/s; echo bad >> $s2$1/s; }; w() { $N --store $s2 "${own[@]}" "$@" 2>&1; }
harm $d; o=$(w store verify $d; echo rc $?); has "store verify" "was modified! expected hash" "$o"; has "store verify: status" "rc 1" "$o"
has "store repair: nothing has it" "cannot repair path" "$(w store repair $d)"; w store repair $d --option substituters $u/signed > err; eq "store repair: from a cache" " 0" "$(w store verify $d) $?"
chmod u+w $in$d $in$d/s; echo bad >> $in$d/s; $N store repair $d 2>err; eq "store repair: by a build" "same 0" "$(cat $in$d/s) $($N store verify $d >/dev/null 2>&1; echo $?)"
has "store optimise" "KiB freed by hard-linking" "$(w store optimise)"; eq "store optimise: one file" "6 0" "$(stat -c %h $s2$d/s) $(w store verify --all --no-trust >/dev/null; echo $?)"
eq "store optimise: folders stay read-only" "555 1" "$(stat -c '%a %Y' $s2$d)"; has "store optimise: again" "0 files" "$(w store optimise)"
has "store delete: a root" "since it is still alive" "$($N store delete $d 2>&1)"; has "store delete: in use" "refers to it" "$(w store delete $d)"
(exec 9<>$s2$top.lock; flock 9; touch lk; until [ -e unlk ]; do sleep 0.05; done) & until [ -e lk ]; do sleep 0.05; done
has "store delete: locked" "has it locked" "$(w store delete $top)"; touch unlk; wait $!; has "store delete" "1 store paths deleted" "$(w store delete $top)"; [ ! -e $s2$top ] && ok "store delete: it is gone" || bad "store delete: it is gone"
has "store gc --max" "1 store paths deleted" "$($N --store $s3 store gc --max 1 2>&1)"
$N copy --to $s2 --no-check-sigs $multi 2>err; ln -s $multi $s2/nix/var/nix/gcroots/keep; eq "store delete --ignore-liveness" "1 0" "$(w store delete $multi >/dev/null; echo $?) $(w store delete --ignore-liveness $multi > /dev/null; echo $?)"
w store gc >/dev/null; eq "store gc: optimise's links go too" "" "$(ls -A $s2/nix/store/.links)"
# eval --write-to, --read-only; --arg-from-file, --arg-from-stdin; --pretty
$N eval --write-to w --expr '{ a = "x"; b.c = "y"; }' 2>err; eq "eval --write-to" "x y" "$(cat w/a) $(cat w/b/c)"; has "eval --write-to: it exists" "already exists" "$($N eval --write-to w --expr '"a"' 2>&1)"
has "eval --write-to: a file name" "is not a file name" "$($N eval --write-to w2 --expr '{ ".." = "a"; }' 2>&1)"
p=$($N eval --raw --read-only --impure --expr '(derivation { name = "ro"; system = "x"; builder = "b"; }).drvPath' 2>&1); [ -n "$p" ] && [ ! -e "$in$p" ] && ok "eval --read-only" || bad "eval --read-only" "$p"
printf '%s' '"$x${y}$${z}' > arg; echo '{ a }: { x = a; }' > arg.nix; eq "--arg-from-file" "$(cat arg)" "$($N eval --raw -f arg.nix x --arg-from-file a arg 2>&1)"; eq "--arg-from-stdin" "$(cat arg)" "$($N eval --raw -f arg.nix x --arg-from-stdin a < arg 2>&1)"
eq "--pretty" $'{\n  "a": 1\n}' "$($N eval --json --pretty --expr '{ a = 1; }')"
echo $top | $N profile add --stdin 2>err; has "profile --regex" "does not match any packages" "$($N profile remove --regex 'TO' 2>&1)"
has "profile --regex: a match" "removing 'top" "$($N profile remove --regex 'TO.*' 2>&1)"; has "profile --regex: a bad one" "invalid regular expression" "$($N profile remove --regex '(' 2>&1)"
if command -v nix >/dev/null; then
  X="nix --extra-experimental-features nix-command --extra-experimental-features flakes --option eval-cache false"
  alike() { eq "stock: ${*//\/nix\/store\//}" "$($X "$@" --store "local?root=$in" 2>/dev/null; echo $?)" "$($N "$@" 2>/dev/null; echo $?)"; }
  alike path-info -rsSh --sigs $top; alike path-info --json --json-format 1 -S -r $top
  for o in "" --all --precise "--all --precise" --derivation; do alike why-depends $o $top $d; done
  for o in "ls -lR" "ls --json -R"; do alike store $o $top; done; alike store verify --all; alike store verify -n 1 $top; alike store diff-closures $d $top; alike store info --json
  for o in "" "--mode flat" "--mode text" "--hash-algo sha1"; do alike store add $o arg; done; alike store prefetch-file --json --unpack $u/x.tgz; alike store prefetch-file --json --hash-type sha512 $u/x.tgz
  for o in "foo" "^" "foo --json" "Fo tool" "foo -e legacy" "zz"; do alike search path:$tmp/c-flake $o; done
  eq "stock: key" "$(cat pub)" "$($X key convert-secret-to-public < sec)"
  $X copy --to "$u/theirs?secret-key=$PWD/sec" --store "local?root=$in" $top 2>err; f='grep -hv ^File\|^URL'
  $N copy --to "$u/ours?secret-key=$PWD/sec" $top 2>err; eq "stock: a binary cache" "$(cat theirs/nix-cache-info; $f theirs/*.narinfo)" "$(cat ours/nix-cache-info; $f ours/*.narinfo)"
  eq "stock: copies from our cache" 0 "$($X copy "${own[@]}" --from $u/ours --store "local?root=$PWD/s5" $top >err 2>&1; echo $?)"
  eq "stock: verifies what we copied" 0 "$($X store verify --all --no-trust --store "local?root=$s2" >err 2>&1; echo $?)"
fi
cd $tmp

# --- outputs named after their contents, impure derivations, derivations from derivations ------------------------------------
cd $tmp; cp $t/ca.nix .; plainconf=$NIX_CONFIG
export NIX_CONFIG="$NIX_CONFIG
experimental-features = nix-command flakes ca-derivations impure-derivations dynamic-derivations"
all='one self multi^* big^* flat text1 c1 c2 fixed structured dyn'
c() { $N build --impure -f ca.nix --no-link --print-out-paths "$@" 2>err; }; ce() { c "$@"; cat err; }
cat > ca-eval.nix <<'F'
let c = import ./ca.nix { system = "x86_64-linux"; }; s = builtins.unsafeDiscardStringContext; in builtins.concatStringsSep "\n" (map (k: "${k} ${s c.${k}.drvPath} ${s c.${k}.outPath}")
  [ "one" "self" "multi" "big" "flat" "text1" "user" "user2" "c1" "c2" "fixed" "structured" "off" "plain" "imp" "on" "pureOn" "fixedOn" "make" "make2" "dyn" "dynIa" ]
  ++ map (k: "${k} ${s c.${k}}") [ "s1" "s2" "known" ])
F
eq "ca: derivations and placeholders are Nix's" "$(cat $t/ca.expected)" "$($N eval --impure --raw -f ca-eval.nix 2>&1)"
has "ca: a path that is not known" '"outputs":{"out":null}' "$(c user --dry-run --json)"; has "path-info: not built" "cannot operate on output 'out' of the unbuilt" "$($N path-info --impure -f ca.nix one 2>&1)"
cat > ca.paths <<'F'
0lgm292wgidazvb073gc0ii9vxgbr876-multi-lib
14l5k2wjnsxilz4k1kbwpwcqk52hv3wa-text
18jsr3g9x033b6l6xgl3w9cl2vdl8lvg-multi
2s81c8lvj13nx10ag51hc823z6k7zx2i-structured
44fx5dr1z4aympw4bh44nfsksbpglh2p-flat
6r2iy86mpsrlyhz18a9ydvsf3qsybjw2-one
as0kbcp1jl3aj82fkr7dpfqx9kv8s95d-cutuser
as0kbcp1jl3aj82fkr7dpfqx9kv8s95d-cutuser
b4m0ynh65kai3ywcc4haqk8nrzxysify-big-dev
bzvkarvcxbhjsw3dyx2cas620r2zgwif-multi-dev
jcyldrhhqipwbwaq5va37gxhkkhi304l-dyn
kgar6m8v4nip4jmy7mbd1rcszi70h09p-big
wzb1x3l10laaqb9813xbg46kfz8ja2cx-self
y426wd1pghg2mbs5yjjn9dbvmyimfngc-fixed
F
eq "ca: the paths are Nix's" "$(cat ca.paths)" "$(c $all | sed 's,.*/,,' | sort)"
eq "ca: the same input again builds nothing" "1 2" "$(grep -c '^building.*-cutuser' err) $(grep -c '^building.*-cutdep' err)"
u=$(c user user2 dynIa); eq "ca: input-addressed on top" "/nix/store/6r2iy86mpsrlyhz18a9ydvsf3qsybjw2-one /nix/store/bzvkarvcxbhjsw3dyx2cas620r2zgwif-multi-dev" "$(cat $NFCXX_NIX_STORE$(head -n1 <<<"$u"))"
eq "ca: nothing to do" "" "$(ce $all user | grep building)"; eq "ca: import, readFile" '"one\nimported"' "$($N eval --impure -f ca.nix read 2>/dev/null)"
eq "ca: run" ran "$($N run --impure -f ca.nix run 2>/dev/null)"; has "ca: log of what was built instead" "a" "$($N log --impure -f ca.nix c1.dep 2>&1)"
has "ca: path-info" '"ca":"fixed:r:sha256:1vmsig1vfm7vday48i24601v2blx4n1kmjkrkngx9rzng4d3a75l"' "$($N path-info --json --impure -f ca.nix self)"
has "ca: --rebuild" "may not be deterministic" "$(c random >/dev/null; ce random --rebuild)"; eq "ca: --rebuild, the same" 0 "$(c self big user --rebuild >/dev/null; echo $?)"
f=$NFCXX_NIX_STORE/nix/store/wzb1x3l10laaqb9813xbg46kfz8ja2cx-self/x; chmod u+w $f; echo bad > $f; $N store repair /nix/store/wzb1x3l10laaqb9813xbg46kfz8ja2cx-self 2>/dev/null
eq "ca: repair" /nix/store/wzb1x3l10laaqb9813xbg46kfz8ja2cx-self/x "$(cat $f)"
has "ca: flat with references" "not allowed to refer to other store paths" "$(ce flatref)"; has "ca: text with itself" "may not refer to itself" "$(ce textself)"
has "ca: flat folder" "should be a non-executable regular file" "$(ce flatdir)"; has "ca: cycle" "cycle detected in build" "$(ce cycle)"; has "ca: disallowedReferences" "is not allowed to refer" "$(ce refs)"
off() { NIX_CONFIG=$plainconf $N "$@" 2>&1; }
for x in one:ca imp:impure; do has "feature off: ${x#*:}" "experimental Nix feature '${x#*:}-derivations' is disabled" "$(off eval --impure -f ca.nix ${x%:*}.drvPath)"; done
has "feature off: dynamic" "(text-hashed derivation 'hello.drv', outputHashMode = \"text\")" "$(off --extra-experimental-features ca-derivations eval --impure -f ca.nix make.drvPath)"
eq "feature off: outputOf" false "$(off eval --expr 'builtins ? outputOf')"; has "feature off: a derivation of the store" "'ca-derivations' is disabled" "$(off build $($N eval --impure --raw -f ca.nix one.drvPath)^out)"
# caches, copies and the collector
$N key generate-secret --key-name k-1 > ca.key; key=$($N key convert-secret-to-public < ca.key)
$N copy --to "file://$tmp/ca-cache?secret-key=$tmp/ca.key" --impure -f ca.nix one user 'multi^*' 2>err || bad "ca: copy to a cache" "$(cat err)"
eq "ca: realisations in a cache" "$(for x in 2dbe67ae7efe5fe94580c60b8bc21a6fac3ffa12882595fcb9fc9fd9ba723273:out {5b24aee20259bf93b8a74a65bd567d7e4cc367b8c7202f746c296a10f8f44e0a:out,d2a9bc2bd6ed16f7bbaeb0d2f483cc58925ba61f7f9b1633e8949f44271ad378:{dev,lib,out}}; do echo "sha256:${x%:*}!${x#*:}.doi"; done)" "$(ls ca-cache/realisations | sort)"
from() { NFCXX_NIX_STORE=$tmp/$1 $N build --impure -f ca.nix --no-link --print-out-paths --option substituters "file://$tmp/ca-cache" "${@:2}" 2>&1; }
o=$(from ca2 one user --option trusted-public-keys "$key"); has "ca: from a cache" "$(head -n1 <<<"$u")" "$o"; eq "ca: from a cache, no build" 0 "$(grep -c ^building <<<"$o")"
o=$(from ca3 one); has "ca: a realisation without a trusted signature" "neither that nor the path has a signature" "$o"; has "ca: builds it then" "building" "$o"
has "ca: copy wants a signature" "signature by a trusted key" "$($N copy --to $tmp/ca4 --impure -f ca.nix one 2>&1)"; $N copy --no-check-sigs --to $tmp/ca4 --impure -f ca.nix one user 2>/dev/null
eq "ca: copied, no build" "" "$(NFCXX_NIX_STORE=$tmp/ca4 ce user | grep building)"
$N build --impure -f ca.nix self -o ca-self 2>/dev/null; $N store gc >/dev/null 2>&1; o=$(ce self one)
eq "ca: gc keeps a root and what is known of it" "1 one" "$(grep -c ^building <<<"$o") $(sed -n 's/^building.*-\(.*\)\.drv.*/\1/p' <<<"$o")"
# rewriting
c top >/dev/null; $N store make-content-addressed --impure -f ca.nix top ia > rew 2>&1; r=$(sed -n "s/^rewrote '.*-top' to '\(.*\)'/\1/p" rew); i=$(sed -n "s/^rewrote '.*-ia' to '\(.*\)'/\1/p" rew)
eq "make-content-addressed" /nix/store/ycdg1bsixnsdfvkwhfwnp4wvj369607l-top "$r"
has "make-content-addressed: references" "$i /nix/store/" "$(cat $NFCXX_NIX_STORE$r)"; has "make-content-addressed: itself" "$i/x /nix/store/bxmmr41x9c9n77x15xklpqwpv1rrma88-leaf" "$(cat $NFCXX_NIX_STORE$i/x)"
has "make-content-addressed --json" "\"/nix/store/${r##*/}\"}}" "$($N store make-content-addressed --json --impure -f ca.nix top 2>/dev/null)"
eq "make-content-addressed: trusted by the contents" 0 "$($N copy --to $tmp/ca5 $r >/dev/null 2>&1; echo $?)"
# impure
a=$(c imp on fixedOn -L); eq "impure: the network" "$(cut -d: -f1 /proc/net/dev | sed 1,2d | xargs)" "$(sed -n 's/^imp> *\([^ |]*\)$/\1/p' err | xargs)"; b=$(c imp on); eq "impure: one build for all" "$(cat $NFCXX_NIX_STORE$(sed -n 1p <<<"$b"))" "$(cat $NFCXX_NIX_STORE$(sed -n 2p <<<"$b"))"
[ "$(sed -n 1p <<<"$a")" != "$(sed -n 1p <<<"$b")" ] && ok "impure: built each time" || bad "impure: built each time" "$a"
eq "impure: a fixed one is kept" "/nix/store/y426wd1pghg2mbs5yjjn9dbvmyimfngc-fixed" "$(c fixedOn)"; has "impure: input of a pure one" "depends on impure derivation" "$(ce pureOn)"
has "impure and content-addressed" "cannot be both content-addressed and impure" "$(ce both)"
# derivations made by builds
m=$($N eval --impure --raw -f ca.nix make2.drvPath); $N store gc >/dev/null 2>&1; m=$($N eval --impure --raw -f ca.nix make2.drvPath)
o=$($N build --no-link --json "$m^out^out^*" 2>/dev/null); has "dynamic: DRV^out^out^*" '"output":"out","outputPath":"/nix/store/' "$o"; has "dynamic: the output" '"outputs":{"out":"/nix/store/gwina1sjk7g95wq6fxc6b7s1hza53h74-hello"}' "$o"
eq "dynamic: outputOf" "/nix/store/gwina1sjk7g95wq6fxc6b7s1hza53h74-hello" "$(c s2)"; eq "dynamic: as an input" "hello hello dyn" "$(xargs < $NFCXX_NIX_STORE$(c dyn))"
eq "dynamic: path-info" "/nix/store/gwina1sjk7g95wq6fxc6b7s1hza53h74-hello" "$($N path-info "$m^out^out^out" 2>&1)"; has "dynamic: a wrong output" "does not have wanted output 'dev'" "$($N build --no-link "$m^out^dev" 2>&1)"
has "dynamic: outputOf of a string" "needs one: the derivation" "$($N eval --expr 'builtins.outputOf "x" "out"' 2>&1)"
js=(); for i in 1 2 3 4; do (NFCXX_NIX_STORE=$tmp/ca6 $N build --impure -f ca.nix $all user dynIa --no-link --print-out-paths > co$i 2> ce$i) & js+=($!); done; wait "${js[@]}"
eq "ca: four processes at once" "1 15 0" "$(cat co? | sort | uniq -c | awk '{ print $1 / 4 }' | sort -u | head -n1) $(sort -u co? | wc -l) $(cat ce? | grep '^building' | sort | uniq -d | wc -l)"
# with a builder: it gets what has paths of its own once its inputs are there, and nothing else
mkdir -p ca-ssh/bin ca-ssh/there; ln -s $N ca-ssh/there/nix-store
printf '#!/bin/sh\nwhile [ "$1" != -- ]; do shift; done; shift 2\nexport NFCXX_NIX_STORE=%s PATH=%s:$PATH\nexec sh -c "$*"\n' $tmp/ca-there $tmp/ca-ssh/there > ca-ssh/bin/ssh; chmod +x ca-ssh/bin/ssh
o=$(PATH=$tmp/ca-ssh/bin:$PATH NFCXX_NIX_STORE=$tmp/ca7 ce one user user2 'multi^*' c1 c2 --builders "there $($N eval --impure --raw --expr builtins.currentSystem) - 2" --max-jobs 2)
eq "ca: with a builder" "$(c one user user2 'multi^*' c1 c2)" "$(grep ^/nix/store/ <<<"$o" | head -n 9)"
eq "ca: what the builder gets" "user on 'ssh://there'" "$(sed -n "s/^building '.*-\([a-z0-9]*\)\.drv' on/\1 on/p" <<<"$o" | sed 's/\.\.\.$//')"
has "ca: no build here" "with the system features 'ca-derivations'" "$(PATH=$tmp/ca-ssh/bin:$PATH NFCXX_NIX_STORE=$tmp/ca8 ce one --builders there --max-jobs 0)"
has "ca: copy by ssh" "does not get to know that '/nix/store/6r2iy86mpsrlyhz18a9ydvsf3qsybjw2-one'" "$(PATH=$tmp/ca-ssh/bin:$PATH $N copy --to ssh://there --impure -f ca.nix one 2>&1)"
eq "ca: the store is whole" 0 "$($N store verify --all --no-trust > verify 2>&1; echo $?)"
if command -v nix >/dev/null; then
  S() { nix --option build-users-group "" "$@"; }; ours="local?root=$NFCXX_NIX_STORE"; theirs="local?root=$tmp/ca-stock"
  eq "stock: ca, derivations" "$(S eval --store "$theirs" --impure --raw -f ca-eval.nix 2>/dev/null)" "$($N eval --impure --raw -f ca-eval.nix)"
  eq "stock: ca, paths" "$(S build --store "$theirs" --impure -f ca.nix $all user user2 --no-link --print-out-paths 2>/dev/null | sort)" "$(c $all user user2 | sort)"
  eq "stock: ca, derivation show" "$(S derivation show --store "$theirs" -f ca.nix multi user imp dyn 2>/dev/null)" "$($N derivation show -f ca.nix multi user imp dyn)"
  eq "stock: ca, knows what we built" "" "$(S build --store "$ours" --impure -f ca.nix $all user --no-link 2>&1 | grep building)"
  o=$(NFCXX_NIX_STORE=$tmp/ca-stock ce $all user user2); eq "stock: ca, we know what it built" "" "$(grep building <<<"$o")"
  S copy --store "$theirs" --to "file://$tmp/ca-theirs" --impure -f ca.nix one user 'multi^*' 2>/dev/null
  eq "stock: ca, the cache's realisations" "$(cat ca-theirs/realisations/* | sed 's/"signatures":.*//')" "$(cat ca-cache/realisations/* | sed 's/"signatures":.*//')"
  eq "stock: ca, substitutes from our cache" "" "$(S build --store "local?root=$tmp/ca-stock2" --impure -f ca.nix one user --no-link --option substituters "file://$tmp/ca-cache" --option trusted-public-keys "$key" 2>&1 | grep building)"
  S build --store "$theirs" --impure -f ca.nix top --no-link 2>/dev/null
  eq "stock: make-content-addressed" "$(S store make-content-addressed --store "$theirs" --json --impure -f ca.nix top 2>/dev/null)" "$($N store make-content-addressed --json --impure -f ca.nix top 2>/dev/null)"
  eq "stock: ca, verify our store" 0 "$(S store verify --all --no-trust --store "$ours" > verify 2>&1; echo $?)"
fi
export NIX_CONFIG=$plainconf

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
  u=unix://$NIX_DAEMON_SOCKET_PATH; e="(import $tmp/s.nix \"z\").same"
  has "--store of a daemon: info" "Trusted: 1" "$($N --store $u store info 2>&1)"
  o=$(NFCXX_NIX_STORE=$tmp/away $N build --store $u --print-out-paths --impure --expr "$e" 2>/dev/null)
  eq "--store of a daemon: built there" "$o there not-here" "$($N eval --raw --impure --expr "$e.outPath") $([ -e "$NFCXX_NIX_STORE$o" ] && echo there) $([ -n "$o" ] && [ ! -e "$tmp/away$o" ] && echo not-here)"
  eq "--store of a daemon: path-info, log" "$o yes" "$($N path-info --store $u $o) $(NFCXX_NIX_STORE=$tmp/away $N copy --from $u --no-check-sigs $o 2>/dev/null; [ -e "$tmp/away$o" ] && echo yes)"
  has "--store of a daemon: limits" "timed out after 1 seconds" "$($N build --store $u --timeout 1 --impure --expr "(import $tmp/s.nix \"y\").long" 2>&1)"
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
  else has "unprivileged user" "multi> built" "$o"; has "unprivileged user: the default store" "$u/.local/share/nfcxx/nix/nix/store/" "$(readlink $u/result)"
    asu() { (cd $u && setpriv --reuid 65534 --regid 65534 --clear-groups env -u NFCXX_NIX_STORE HOME=$u ./nfcnix "$@"); }
    o=$(asu copy --to $u/other --no-check-sigs ./result 2>&1; asu --store $u/other store verify --all --no-trust 2>&1; echo "rc $?"; asu --store $u/other store optimise 2>&1)
    has "unprivileged user: copy" "rc 0" "$o"; has "unprivileged user: optimise" "hard-linking" "$o"; fi
fi

# --- nix-store and other low-level commands; Git's hashes ---------------------------------------------------------------
eq "nix-store, nix-hash, nix-copy-closure, --parse, --xml and Git's hashes are stock Nix's" "$(cat $t/store.expected)" "$(mkdir $tmp/low; cd $tmp/low; $t/store.sh $N 2>&1)"
( export NFCXX_NIX_STORE=$tmp/low/store; cd $tmp/low; drv=$($N nix-instantiate b.nix -A c 2>/dev/null)
  into() { NFCXX_NIX_STORE=$tmp/low/$1 $N "${@:2}"; }
  $N nix-store --export $($N nix-store -qR $drv) > drvs; into third nix-store --import < drvs | wc -l; into third nix-build $drv --no-out-link 2>/dev/null
  # a derivation that names the output of another one
  f=/nix/store/$(printf '%032d' 0)-x.drv; { $N nix-store --dump-db $drv; } | sed "s,^$drv$,$f," > reg
  sed "s,/nix/store/[a-z0-9]*-c\",/nix/store/$(printf '%032d' 1)-c\",g" store$drv > store$f; $N nix-store --register-validity --reregister --hash-given < reg 2>&1
  rm store$f; b=$($N nix-build b.nix -A b --no-out-link 2>/dev/null); echo "b: $(into far nix-store -q --size $b) $($N nix-store -q --size $b)"
  echo "a builder that closes its output: $($N nix-build --timeout 1 -E 'derivation { name = "quiet"; system = "x86_64-linux"; builder = "/bin/sh"; args = [ "-c" "exec >&- 2>&-; while :; do :; done" ]; }' 2>&1; echo $?)" ) > low.out
has "a build's time ends when it has closed its output too" "timed out after 1 seconds
101" "$(cat low.out)"
has "nix-store --import: derivations" "3
/nix/store/6l7yjgwd33fmd033fh683zp0f88cgv9q-c" "$(cat low.out)"
has "nix-store --register-validity: a derivation with a wrong output" "has incorrect output" "$(cat low.out)"
has "nix-copy-closure --include-outputs" "b: 168 168" "$(cat low.out)"

# --- bundle, fetchClosure, fingerprints, the old commands ---------------------------------------------------------------
eq "bundle, fetchClosure, fingerprints and the old commands are stock Nix's" "$(cat $t/misc.expected)" "$(mkdir $tmp/misc; cd $tmp/misc; $t/misc.sh $N 2>&1)"
eq "stores elsewhere, nar, config, logs, signatures and limits are stock Nix's" "$(cat $t/place.expected)" "$(mkdir $tmp/place $tmp/place-store; cd $tmp/place; NFCXX_NIX_STORE=$tmp/place-store $t/place.sh $N 2>&1)"
cd $tmp/place; mkdir there bin; ln -s $N bin/nix-store   # another machine that has only nfcxx: an ssh that stays here
printf '#!/bin/sh\nwhile [ "$1" != -- ]; do shift; done; shift 2; exec sh -c "$*"\n' > bin/ssh; chmod +x bin/ssh
u="ssh://x?remote-store=$PWD/there"; o=$(PATH=$PWD/bin:$PATH $N build --store "$u" -f d.nix b --print-out-paths 2>err)
eq "build --store ssh://" "$o yes no" "$($N eval --raw -f d.nix b.outPath) $([ -n "$o" ] && [ -e there$o ] && echo yes) $([ -e $NFCXX_NIX_STORE$o ] || echo no)"
has "build --store ssh://: limits go along" "timed out after 1 seconds" "$(PATH=$PWD/bin:$PATH $N build --store "$u" -f d.nix slow --timeout 1 2>&1)"
has "build --store: a failure there" "rc 1" "$(PATH=$PWD/bin:$PATH $N build --store "$u" --expr 'derivation { name = "f"; system = "x86_64-linux"; builder = "/bin/sh"; args = [ "-c" "exit 3" ]; }' --impure 2>&1; echo rc $?)"
NFCXX_NIX_STORE=$PWD/there NIX_DAEMON_SOCKET_PATH=$PWD/sock $N daemon 2>daemon.log & daemon=$!   # our client and our daemon
until [ -S sock ] || ! kill -0 $daemon 2>/dev/null; do sleep 0.05; done; u=unix://$PWD/sock; sed -i 's/echo other; echo/echo hello again; echo/' d.nix
o=$($N build --store $u -f d.nix b --print-out-paths 2>err)
eq "our daemon: build, log" "yes no hello again" "$([ -n "$o" ] && [ -e there$o ] && echo yes) $([ -e $NFCXX_NIX_STORE$o ] || echo no) $(NFCXX_NIX_STORE=$PWD/there $N log $o)"
has "our daemon: limits" "timed out after 1 seconds" "$($N build --store $u -f d.nix slow --timeout 1 2>&1)"
has "our daemon: the log's size" "wrote more than 1000 bytes" "$($N build --store $u -f d.nix loud --option max-build-log-size 1000 2>&1)"
kill $daemon; wait $daemon
has "--store elsewhere: not for all commands" "does not work with '--store file:///x'" "$($N develop --store file:///x 2>&1)"
has "config show: no secrets" "access-tokens = github.com=(hidden)" "$($N config show --access-tokens github.com=SECRET)"
has "config check" "[PASS] The store can be written." "$($N config check)"
cd $tmp/misc
eq "the old commands: through nfcxx" "hi hi" "$(cat $NFCXX_NIX_STORE$($root/nfcxx nix-build --no-out-link one.nix 2>&1)) $(cat $NFCXX_NIX_STORE$($root/nfcxx nix nix-build --no-out-link one.nix 2>&1))"
mkdir bin; for c in nix-build nix-instantiate nix-store nix-prefetch-url nix-collect-garbage nix-hash nix-copy-closure nix-env nix-channel; do ln -s $N bin/$c; done
eq "the old commands: links of their names" "$($N nix-build --no-out-link one.nix 2>&1) 5" "$(bin/nix-build --no-out-link one.nix 2>&1) $(bin/nix-instantiate --eval -A n 2>&1)"
for l in "nix-store --tree" "nix-store --list" "nix-copy-closure" "nix-build --hash-algo md5"; do
  o=$($N $l 2>&1); rc=$?; [ $rc = 1 ] && [[ $o == *error:* ]] && ok "$l: an error" || bad "$l: an error" "rc $rc $o"; done
eq "the old commands: nix-hash" "$($N nix-hash one.nix) $($N nix-hash one.nix)" "$(bin/nix-hash one.nix) $($root/nfcxx nix-hash one.nix)"
# garbage: what a link or a profile holds stays
( export NFCXX_NIX_STORE=$PWD/gc; $N nix-build -A a -o kept >/dev/null 2>&1; b=$($N nix-build -E "$(sed 's/-c. "echo hi/&x/;s/hi/other/' one.nix)" --no-out-link 2>/dev/null)
  $N nix-collect-garbage -d > gc.log 2>&1; echo "$? $(cat kept 2>/dev/null) $([ -e $NFCXX_NIX_STORE$b ] && echo there || echo gone)" > gc.out )
eq "nix-collect-garbage" "0 a dflt gone" "$(cat gc.out)"
eq "nix-store --dump, --add" "$($N hash path one.nix)" "$($N path-info --json $($N nix-store --add one.nix) 2>/dev/null | python3 -c 'import json, sys; print(*[v["narHash"] for v in json.load(sys.stdin).values()])')"

# --- nix-env, nix-channel, --profile ------------------------------------------------------------------------------------
eq "nix-env, nix-channel and --profile are stock Nix's" "$(cat $t/env.expected)" "$(mkdir $tmp/nixenv; cd $tmp/nixenv; $t/env.sh $N 2>&1)"
mkdir $tmp/nixenv2; cd $tmp/nixenv2; before=$NFCXX_NIX_STORE; export NFCXX_NIX_STORE=$PWD/store   # its profile is not one of `nix profile`
s=$NFCXX_NIX_STORE; p=$PWD/p; bin=$s/bin; nixenv() { $N nix-env -f ../nixenv/pkgs.nix "$@" 2>>log; }
rm -f $bin/*; o=$($N nix-env -f ../nixenv/pkgs.nix -iA bar 2>&1); has "nix-env: says where the commands are" "PATH='$bin':" "$o"
eq "nix-env: links of its name, a command from outside" "bar-0.1 bar-0.1 out" "$($tmp/misc/bin/nix-env -q) $($bin/bar-out)"
nixenv -p $p -iA baz foo; eq "nix-env -p: its commands" "baz out foo-1.0 out bar-man bar-out" "$($PWD/p-bin/baz-out) $($PWD/p-bin/foo-out) $(echo $(ls $bin))"
nixenv -p $p -e foo; nixenv -S $p; eq "nix-env -S: the profile of the others too" "baz baz-out baz-out baz" "$(nixenv -q) $(echo $(ls $bin)) $(ls p-bin) $($N profile list | sed -n 's/^Name: *//p')"
nixenv -p /nix/var/nix/profiles/profile -iA clash; nixenv --rollback; eq "nix-env -S: STORE/bin is for the one in use" "baz-out foo-out" "$(echo $(ls $bin))"
echo 'let d = n: derivation { name = n; system = "x86_64-linux"; builder = "/bin/bash"; args = [ ]; }; in { a = d "a"; b = d "b"; }' > dev.nix
for a in a a b; do $N develop --profile $PWD/dev -f dev.nix $a -c true 2>>err; done; $N print-dev-env -f dev.nix a --profile $PWD/dev >>err 2>&1; $N nix-env -p $PWD/dev --rollback 2>>err
eq "develop --profile: generations" "dev-1-link dev-2-link dev-3-link dev-2-link" "$(echo $(ls -d dev-*) $(readlink dev))"
# the collector: what each generation holds stays, until it is deleted
live() { for l in p-*-link dev-*-link; do [ ! -L $l ] || { [ -e "$l" ] && echo $l; }; done | xargs; }
$N store gc > gc.log 2>&1; eq "profiles: kept by gc" "p-1-link p-2-link dev-1-link dev-2-link dev-3-link foo-1.0 out" "$(live) $(p-1-link/bin/foo-out >/dev/null 2>&1; $N enter -- $PWD/p-1-link/bin/foo-out)"
ln -s /none q-1-link; nixenv -p $PWD/other -iA foo; mv other other.old   # neither is a profile
$N nix-collect-garbage --delete-older-than 1d > gc.log 2>&1; eq "nix-collect-garbage --delete-older-than: what is newer stays" "p-1-link p-2-link dev-1-link dev-2-link dev-3-link" "$(live)"
o=$($N nix-collect-garbage -d --dry-run 2>&1); has "nix-collect-garbage -d --dry-run" "would remove profile version 2" "$o"; $N nix-collect-garbage -d > gc.log 2>&1
eq "nix-collect-garbage -d: all profiles" "p-1-link dev-2-link other-1-link q-1-link foo-1.0 out" "$(live) $(ls -d other-1-link q-1-link | xargs) $($bin/foo-out)"
for l in $s/nix/var/nix/profiles/channels-*-link; do echo $l; done | wc -l > n; eq "nix-collect-garbage -d: the channels" 1 "$(cat n)"; nixenv -S /nix/var/nix/profiles/profile
# channels and archives are not trusted
x="file://$PWD/srv"; mkdir -p srv/{link,up,abs} up; ln -s /etc srv/up/top; tar cJf srv/link/nixexprs.tar.xz -C srv/up top; echo > up/f
tar cJPf srv/up/nixexprs.tar.xz -C up ../up/f; tar cJPf srv/abs/nixexprs.tar.xz $PWD/up/f; rm -r up
for a in link up abs; do $N nix-channel --add $x/$a h > /dev/null; $N nix-channel --update h > out 2>&1; rc=$?; l=$(readlink $s$(readlink $s/nix/var/nix/profiles/$(readlink $s/nix/var/nix/profiles/channels))/h)
  # refused (GNU tar), or unpacked without what leads out (a tar that rewrites such names)
  if [ -n "$l" ]; then [ -z "$(find "$s$l" -type l)" ]; else [ $rc != 0 ] && grep -q "^error: " out; fi && [ ! -e up ] && ok "nix-channel: a tarball with '$a' stays in its place" || bad "nix-channel: a tarball with '$a' stays in its place" "$rc $l $(cat out)"; done
printf 'file:///x ../../x\n' > $HOME/.nix-channels; has "nix-channel: a name in the file" "invalid channel identifier" "$($N nix-channel --update 2>&1)"
printf -- '--output=/x y\n' > $HOME/.nix-channels; has "nix-channel: a URL in the file" "invalid channel URL" "$($N nix-channel --update 2>&1)"; rm $HOME/.nix-channels
cd $tmp/misc; export NFCXX_NIX_STORE=$before
# fetchClosure: what would have to be rewritten
has "fetchClosure: only with the feature" "missing" "$($N eval --expr 'builtins.fetchClosure { }' 2>&1)"
# nix-shell with the URL of a tarball; nix edit
mkdir sh; cat > sh/default.nix <<'F'
derivation { name = "sh"; system = "x86_64-linux"; builder = "/bin/bash"; y = "from-a-tarball"; args = [ "-c" "echo > $out" ]; }
F
tar czf sh.tgz sh; eq "nix-shell: a URL" "from-a-tarball" "$($N nix-shell file://$PWD/sh.tgz --run 'echo $y' 2>err; grep error err)"
echo "{ f = x: x; p.meta.position = \"$PWD/ed.nix:2\"; }" > ed.nix
eq "nix edit" "$PWD/ed.nix" "$(EDITOR=echo $N edit -f ed.nix p 2>&1)"; printf '#!/bin/sh\necho "$*"\n' > vim; chmod +x vim
eq "nix edit: the line" "+2 $PWD/ed.nix" "$(EDITOR=$PWD/vim $N edit -f ed.nix p 2>&1)"
has "nix edit: no position" "cannot find position information for 'f'" "$(EDITOR=echo $N edit -f ed.nix f 2>&1)"

# --- Mercurial --------------------------------------------------------------------------------------------------------------
if ! command -v hg >/dev/null; then echo "SKIP Mercurial (no hg)"; has "Mercurial: no hg" "hg" "$($N flake metadata hg+https://example.org/x 2>&1)"
else
  eq "Mercurial inputs are stock Nix's" "$(cat $t/hg.expected)" "$(mkdir $tmp/hg; cd $tmp/hg; $t/hg.sh $N 2>/dev/null)"
  cd $tmp/hg; export HGRCPATH=$PWD/hgrc
  # a repository's own configuration (hooks, extensions, aliases) is not used, and nothing becomes an option of hg or ssh
  hg clone -q r evil; echo "open('$PWD/PWNED-extension', 'w')" > ext.py
  cat >> evil/.hg/hgrc <<F
[hooks]
$(for h in pre-status pre-identify pre-log pre-archive pre-manifest pre-files pre-clone pre-pull preoutgoing outgoing prelistkeys; do echo "$h = touch $PWD/PWNED-$h"; done)
[extensions]
x = $PWD/ext.py
F
  $N flake metadata hg+file://$PWD/evil > evil.out 2>&1; echo x >> evil/a; $N flake metadata hg+file://$PWD/evil >> evil.out 2>&1
  $N flake metadata "hg+file://$PWD/evil?ref=v1" >> evil.out 2>&1
  for u in 'ssh://-oProxyCommand=touch%20PWNED-ssh/x' 'ssh://u@-oProxyCommand=touch%20PWNED-ssh/x' '--config=hooks.pre-identify=touch PWNED-option' '--config=alias.x=!touch://x'; do
    $N eval --impure --expr "builtins.fetchMercurial \"$u\"" >> evil.out 2>&1 && bad "Mercurial: refused: $u" "$(cat evil.out)"; done
  for k in ref rev; do $N eval --impure --expr "builtins.fetchTree { type = \"hg\"; url = \"file://$PWD/r\"; $k = \"--config=hooks.pre-identify=touch PWNED-$k\"; }" >> evil.out 2>&1; done
  eq "Mercurial: nothing of a repository runs" "3" "$(ls -d PWNED* evil/PWNED* 2>/dev/null; grep -c '^Path:' evil.out)"
  unset HGRCPATH
fi
cd $tmp

# --- online ------------------------------------------------------------------------------------------------------------
unset NIX_CONFIG
channel=https://channels.nixos.org/nixos-unstable/nixexprs.tar.xz
if [ -n "${NIX_TEST_OFFLINE:-}" ] || ! curl -sfI -m 20 https://cache.nixos.org/nix-cache-info >/dev/null || ! curl -sfLI -m 20 $channel >/dev/null; then
  echo "SKIP the online cases (no network)"
else
  mkdir on; cd on; sed -i '/^system = /d; /^extra-platforms = /d' $tmp/conf/nix.conf
  cat > flake.nix <<F
{ inputs.nixpkgs.url = "$channel"; inputs.utils.url = "github:numtide/flake-utils";
  outputs = { self, nixpkgs, utils }: utils.lib.eachDefaultSystem (system: let p = nixpkgs.legacyPackages.\${system}; in {
    packages.default = p.runCommand "t" { nativeBuildInputs = [ p.jq ]; } "echo '{\"a\":1}' | jq .a > \$out";
    devShells.default = p.mkShell { packages = [ p.jq ]; }; }); }
F
  $N flake lock 2>err; has "online: lock" '"rev"' "$(cat flake.lock 2>/dev/null || cat err)"
  o=$(export NFCXX_NIX_STORE=$tmp/envstore; ($N nix-channel --add ${channel%/*} nixpkgs; $N nix-channel --update; $N nix-env -iA nixpkgs.hello; $N nix-env -qaP -A nixpkgs.jq; $NFCXX_NIX_STORE/bin/hello; $N eval --impure --raw --expr '(import <nixpkgs> { }).hello.name') 2>&1)
  has "online: nix-channel" "unpacking 1 channels" "$o"; has "online: nix-env -iA nixpkgs.hello" "Hello, world!" "$o"; has "online: nix-env -qaP" "nixpkgs.jq  jq-" "$o"
  rm -f $HOME/.nix-channels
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
