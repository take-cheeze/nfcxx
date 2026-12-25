#!/usr/bin/env bash
# Settings as flags, log formats, hooks around builds, restricted evaluation and the debugger (docs/notes/nix.md): settings.sh NFCNIX
# prints what they give. Run it in a new directory, with the sandbox-paths of run.sh in NIX_CONFIG.
N=$1 d=$PWD
export HOME=$d/h NFCXX_NIX_STORE=$d/store NIX_CONF_DIR=$d/no-conf TERM=dumb; mkdir h
unset XDG_CONFIG_HOME XDG_CACHE_HOME NIX_PATH FOO
clean() { sed -E "s,$d,D,g; s,[a-z0-9]{32}-,HASH-,g; s,nfcxx-[A-Za-z0-9]{6}/,nfcxx-X/,g; s,\"id\":[0-9]+,\"id\":N,g; s,at [0-9]{15}[0-9]+,at T,; s,only .* left,only SOME left,; s, [0-9.]+ KiB freed, SOME freed,"; }
t() { echo "--- $*" | clean; "$N" "$@" </dev/null 2>&1 | clean; [ "${PIPESTATUS[0]}" = 0 ] || echo "exit"; }
e() { t eval "${@:2}" --expr "$1"; }

echo "=== settings"
e 1 --option foo-bar 1
NIX_CONFIG="foo-bar = 1
max-free = x" e 1
e 1 --max-free 5G --no-keep-outputs --extra-experimental-features ca-derivations
e 1 --foo-bar 1
t config show max-free; t config show max-free --max-free 2K
e 'builtins.warn "w" 1' --abort-on-warn
e 'builtins.traceVerbose "w" 1' --trace-verbose
e '(x: x) 1' --trace-function-calls
e 'let f = x: f (x+1); in f 1' --max-call-depth 20
e builtins.currentSystem --impure --eval-system foo-linux
export NIX_PATH=a=/etc
e builtins.nixPath --impure --json --nix-path b=/usr
e builtins.nixPath --impure --json -I c=/tmp
e builtins.nixPath --impure --json --extra-nix-path b=/usr
unset NIX_PATH
NIX_CONFIG='nix-path = d=/etc' e builtins.nixPath --impure --json
for l in url short-path absolute-path; do for m in warn fatal; do e '[http://a.b/c (baseNameOf a/b) /etc]' --impure --lint-$l-literals $m; done; done
"$N" eval --eval-profiler flamegraph --eval-profiler-frequency 2000 --eval-profile-file prof --expr 'let f = x: if x == 0 then 0 else builtins.length (builtins.sort (a: b: a > b) (builtins.genList (y: y * x) 3000)) + f (x - 1); in f 30'
grep -cvE '^«string»:1:[0-9]+(:[^;]*)?(;.*)? [0-9]+$' prof; grep -c 'primop sort' prof | sed 's/^[1-9].*/sorts/'

echo "=== restricted"
echo hi > f; echo '1 + 1' > two.nix; mkdir ok; ln -s /etc ok/out; r="--impure --restrict-eval"
e "builtins.readFile $d/f" $r
e "builtins.readFile <x>" $r -I x=$d/f
e "import <x>" $r -I x=$d/two.nix
e "builtins.readFile <x/out/passwd>" $r -I x=$d/ok
e "builtins.pathExists $d/f" $r
e 'builtins.getEnv "HOME"' $r
e 'builtins.fetchurl "http://127.0.0.1:1/x"' $r
e 'builtins.fetchurl "http://127.0.0.1:1/x"' $r --allowed-uris http://127.0.0.1:1/ --download-attempts 1 2>&1 | grep -c 'unable to download'
t eval $r -f two.nix
t nix-instantiate --eval -E "builtins.readFile $d/f" --restrict-eval; t nix-instantiate --eval -E '1 + 1' --restrict-eval --log-format raw

echo "=== builds"
cat > d.nix <<'F'
{ n }: derivation { name = n; system = builtins.currentSystem; builder = "/bin/sh";
  args = [ "-c" ''echo '@nix { "action": "setPhase", "phase": "xPhase" }'; echo hi; pwd; echo ${n} > $out'' ]; }
F
b() { t build -f d.nix --no-link --argstr n "$@"; }
b a --log-format internal-json
b b --log-format raw
b c --log-format raw-with-logs
b d --json-log-path "$d/log"; clean < log
b e -L --sandbox-build-dir /bb
b f --no-keep-build-log; t log -f d.nix --argstr n f; t log -f d.nix --argstr n e
b g --log-format foo
b h --no-print-missing
p=$("$N" build -f d.nix --no-link --argstr n b --print-out-paths 2>/dev/null); chmod u+w "store$p"; echo bad > "store$p"
b b --repair; cat "store$p"
mkdir bd; b i -L --build-dir "$d/bd"; ls bd
b j --auto-optimise-store; cp d.nix d2.nix; sed -i 's/name = n/name = "x${n}"/' d2.nix; t build -f d2.nix --no-link --argstr n j --auto-optimise-store; stat -c %h store/nix/store/*j
b k --min-free 900T
e '(import ./d.nix { n = "l"; }).outPath + builtins.readFile (import ./d.nix { n = "l"; })' --impure --trace-import-from-derivation
cat > r.nix <<'F'
derivation { name = "r"; system = builtins.currentSystem; builder = "/bin/sh"; args = [ "-c" "read x < /proc/sys/kernel/random/uuid; echo $x > $out" ]; }
F
printf '#!/bin/sh\necho "diff $1 $2 $3"; pwd\n' > hook; printf '#!/bin/sh\necho extra-sandbox-paths\necho "/xx=%s/f"\n' "$d" > pre; chmod +x hook pre
t build -f r.nix --no-link; t build -f r.nix --no-link --rebuild --run-diff-hook --diff-hook "$d/hook"
t build --impure --no-link --print-out-paths --pre-build-hook "$d/pre" --expr 'derivation { name = "p"; system = builtins.currentSystem; builder = "/bin/sh"; args = [ "-c" "read x < /xx; echo $x > $out" ]; }'; cat store/nix/store/*-p
cat > i.nix <<'F'
derivation { name = "i"; system = builtins.currentSystem; builder = "/bin/sh"; args = [ "-c" "echo \"$FOO\" > $out" ]; impureEnvVars = [ "FOO" ];
  outputHash = "sha256-U6ndENsf7vb1OGDkaTlQT69a69bwhPFNbRvZmLGcVVk="; outputHashMode = "flat"; }
F
FOO=outside t build -f i.nix --no-link --impure-env FOO=set
FOO=outside t build -f i.nix --no-link --impure-env FOO=set --extra-experimental-features configurable-impure-env
ln -s "$N" nix-build; echo 'echo "shell of $name"' > cmd; ./nix-build --run-env d.nix --argstr n m --run "$(cat cmd)" 2>&1 | clean

echo "=== dirty inputs"
git() { command git -c user.name=t -c user.email=t@example.org -c init.defaultBranch=main "$@"; }
mkdir ga gb; echo '{ outputs = _: { x = 1; }; }' > ga/flake.nix; echo "{ inputs.a.url = \"git+file://$d/ga\"; outputs = { a, ... }: a; }" > gb/flake.nix
for x in ga gb; do git -C $x init -q; git -C $x add .; git -C $x commit -qm 1; echo "# more" >> $x/flake.nix; done
t eval ./gb#x; t flake lock ./gb; ls gb; t eval ./gb#x --no-allow-dirty
"$N" flake lock ./gb --allow-dirty-locks 2>&1 | clean | sed 's/ ([0-9-]*)$//'; ls gb
t flake metadata --no-use-registries nixpkgs

echo "=== debugger"
g() { echo "--- $1: ${*:2}" | clean; printf "$1" | "$N" eval --debugger "${@:2}" 2>&1 | clean; [ "${PIPESTATUS[1]}" = 0 ] || echo "exit"; }
echo 'let f = x: let y = x + 1; in with { z = y; }; if z > 3 then throw "boom ${toString z}" else z; in f 5' > boom.nix
g ':bt\nx\nz\n:st 3\n:st 99\nx\n:c\n' -f boom.nix
g 'x\n:q\n' --expr 'let x = 5; in builtins.break (x + 1)'
g 'x\n:c\n' --expr 'let x = 5; in builtins.break (x + 1)'
g ':c\n' --expr '(builtins.tryEval (throw "a")).success'
g ':c\n' --ignore-try --expr '(builtins.tryEval (throw "a")).success'
g ':c\n:c\n' --debugger-on-warn --debugger-on-trace --expr 'builtins.trace "t" (builtins.warn "w" 1)'
g ':s\n:s\n:q\n' --expr 'let f = x: x + 1; in builtins.break f (f 2)'
