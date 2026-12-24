#!/usr/bin/env bash
# Mercurial inputs (docs/notes/nix.md, "Mercurial"): hg.sh NIX... prints what each reference gives. Run it in a new directory. hg.expected
# is what stock Nix prints (JOBS=1 hg.sh nix --store "local?root=DIR"; two of them at once disturb each other in its cache).
d=$PWD
export HGRCPATH=$d/hgrc HGPLAIN=1 TZ=UTC NIX_CONFIG="experimental-features = nix-command flakes
substituters ="
printf '[ui]\nusername = t\n' > hgrc
tool=("$@")
nix() { command "${tool[@]}" "$@" 2>/dev/null || echo error; }
clean() { sed "s,$d,D,g;s,$u,U,g;s/\(U[^ ]*\)ref=[a-z]*&rev/\1rev/g;s/\x1b\[[0-9;]*m//g"; }
# the cases that change nothing run side by side: "all" waits for them and prints what they gave in their order
u=no-url n=1000 pids=(); mkdir out
job() { n=$((n + 1)); { echo "--- ${*: -1}"; nix "$@"; } 2>&1 | clean > $d/out/$n & pids+=($!); [ ${#pids[@]} -lt ${JOBS:-6} ] || all; }
all() { [ ${#pids[@]} = 0 ] || { wait "${pids[@]}"; cat $d/out/*; for f in $d/out/*; do unlink $f; done; pids=(); }; }
x() { job eval --impure --json --expr "$1"; }
a() { x "let r = $1; in removeAttrs r [ \"outPath\" ] // { path = r.outPath; files = builtins.attrNames (builtins.readDir r); }"; }
m() { job flake metadata --no-write-lock-file "$@"; }
commit() { hg commit -q -d "$1 0" -m "$2"; }

hg init r; cd r
echo '{ description = "hgf"; outputs = { self }: { info = { inherit (self) rev shortRev revCount narHash; }; dirty = self.rev or "none"; }; }' > flake.nix
mkdir sub 'a b'; echo a > a; echo s > sub/s; echo c > 'a b/c d'; printf 'x\r\ny\n' > crlf; echo '#!/bin/sh' > run; chmod +x run; ln -s a link; printf 'syntax: glob\n*.o\n' > .hgignore
hg add -q; commit 1700000000 one; hg tag -d '1700000050 0' v1; hg branch -q feat; echo b > b; hg add -q b; commit 1700000100 two; hg update -q default
r0=$(hg log -r 0 --template '{node}') r1=$(hg log -r 1 --template '{node}') r2=$(hg log -r 2 --template '{node}'); cd ..
R=file://$d/r; F="builtins.fetchMercurial" T="builtins.fetchTree"
a "$F $d/r"; all; a "$F { url = \"$R\"; rev = \"feat\"; name = \"foo\"; }"; a "$F { url = $d/r; rev = \"$r0\"; }"
a "$T { type = \"hg\"; url = \"$R\"; }"; a "$T \"hg+$R?ref=v1\""
for ref in 0 1 tip feat v1 ${r2:0:7} nope -1 --config=x.y=z 'max(all())' '' 'a b' a:b a..b . _b 'default^'; do x "($T { type = \"hg\"; url = \"$R\"; ref = \"$ref\"; }).rev"; done
for rev in $r1 ${r1:0:12} 0000000000000000000000000000000000000001; do x "($T { type = \"hg\"; url = \"$R\"; rev = \"$rev\"; }).revCount"; done
for args in "rev = \"nope\"" "rev = \"--config=x.y=z\"" "ref = \"feat\"" "x = 1"; do x "($F { url = \"$R\"; $args; }).rev"; done
for i in 'url = ""' 'url = "--config=a.b=c"' 'url = "file:///nowhere"' 'url = "ssh://-oProxyCommand=touch%20x/y"' "url = \"file://$d\""; do x "($F { $i; }).rev"; done
for i in 'url = "--config=a://b"' 'url = "x"' "url = \"$R\"; dir = \"x\"" "url = \"$R\"; shallow = true" "url = \"$R\"; name = \"x\""; do x "($T { type = \"hg\"; $i; }).rev"; done
x "($T { type = \"mercurial\"; url = \"$R\"; }).rev"
x "($T { type = \"hg\"; url = \"$R\"; narHash = \"sha256-AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA=\"; }).rev"
for u in hg+https://a.b/c "hg+https://a.b/c?ref=x&dir=d&foo=1" hg+ssh://u@h/p?rev=$r0 hg+file:///x hg+git://x hg:x mercurial+https://x hg+https://a.b/c#x; do
  x "builtins.parseFlakeRef \"$u\""; done
x "builtins.flakeRefToString { type = \"hg\"; url = \"https://x/y?a=b\"; dir = \"d\"; ref = \"r\"; rev = \"$r0\"; }"
all; echo "--- pure"; nix eval --raw --expr "($F { url = $d/r; rev = \"$r0\"; }).branch"; nix eval --expr "($F $d/r).rev"; nix eval --expr "($F { url = $d/r; rev = \"feat\"; }).rev"

for ref in "" "?ref=feat" "?ref=v1"; do m "hg+$R$ref"; done; m --json "hg+$R"
all; for k in info dirty; do echo "--- $k"; nix eval --json "hg+$R?rev=$r2#$k"; done
echo "--- http"; hg serve -R r -p 0 -a 127.0.0.1 --config web.push_ssl=no --print-url > url & server=$!
until [ -s url ]; do sleep 0.05; done; u=$(sed 's,/$,,' url)
# what ref a locked URL gets depends on what stock Nix has in its cache
for q in "ref=v1" "ref=feat" "rev=$r1"; do m "hg+$u/?$q"; done; x "($F { url = \"$u/\"; rev = \"${r2:0:9}\"; }).revCount"; m "hg+$u/nope"; all
{ kill $server; wait $server; } 2>/dev/null; u=no-url

cp -r r d; cd d; echo changed > a; echo new > new; echo unt > untracked; mkdir dd; echo z > dd/z; hg add -q new dd/z; hg rm -q sub/s
D=file://$d/d
a "$F $d/d"; a "$T { type = \"hg\"; url = \"$D\"; }"; a "$T { type = \"hg\"; url = \"$D\"; ref = \"default\"; }"; m "hg+$D"; m --json "hg+$D"; all
echo "--- dirty"; nix eval --json "hg+$D#dirty"
hg revert -q --all --no-backup; unlink sub/s; a "$F $d/d"; all; hg revert -q --all --no-backup; hg branch -q other; hg commit -q -d '1700000500 0' -m other; m "hg+$D"; all
cd ..; mkdir m; cd m; hg init
cat > flake.nix <<F
{ inputs.h.url = "hg+$D"; inputs.g = { url = "hg+$R?ref=feat"; flake = false; }; inputs.t = { type = "hg"; url = "$R"; ref = "v1"; };
  outputs = { self, h, g, t }: { a = [ h.dirty "\${g}" t.rev ]; b = removeAttrs g.sourceInfo [ "outPath" ]; }; }
F
hg add -q flake.nix; echo "--- lock"; nix flake lock "hg+file://$PWD"; clean < flake.lock; hg status; commit 1700000300 x
for k in a b; do nix eval --json "hg+file://$PWD#$k" | clean; done
hg forget -q flake.lock; unlink flake.lock; commit 1700000400 y; echo "--- commit the lock"; nix flake lock --commit-lock-file "hg+file://$PWD"
hg status; hg log --rev tip --template '{desc}\n{files}\n' | clean
cd ..; hg init em; m "hg+file://$d/em"; x "$F $d/em"; all
echo "--- clone"; nix flake clone "hg+$R" --dest $d/cl; ls -A cl
