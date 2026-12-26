#!/usr/bin/env bash
# nix-env, nix-channel and --profile (docs/notes/nix.md): env.sh NFCNIX prints what they do, and env.sh alone what stock Nix does,
# which is env.expected. Run it in a new directory, with the sandbox-paths of run.sh in NIX_CONFIG. Stock Nix runs as root here with
# a copy-on-write layer over /nix, so that nothing of the machine's changes.
if [ $# = 0 ] && [ -z "${ENV_STOCK:-}" ]; then
  mkdir .upper .work; export ENV_STOCK=$PWD
  exec unshare -m --propagation private bash -c 'mount -t overlay overlay -o "lowerdir=/nix,upperdir=$ENV_STOCK/.upper,workdir=$ENV_STOCK/.work" /nix && exec "$0"' "$0"
fi
d=$PWD p=$PWD/p ch=/nix/var/nix/profiles/channels
if [ $# = 0 ]; then root= ch=/nix/var/nix/profiles/per-user/root/channels; old() { "$@"; }; new() { nix "$@"; }
else tool=$1 root=$NFCXX_NIX_STORE; old() { "$tool" "$@"; }; new() { "$tool" "$@"; }; fi
export HOME=$d/home NIX_CONFIG="$NIX_CONFIG
extra-experimental-features = nix-command flakes
flake-registry =
substituters =
extra-nix-path ="
unset NIX_PATH NIX_PROFILE NIX_PROFILES XDG_STATE_HOME; mkdir "$HOME"
# what a command prints, of its messages those about packages and profiles, and its exit code
run() {
  "$@" > out 2> err; local rc=$?
  { grep -E "^(\(dry run|replacing|installing|upgrading|downgrading|uninstalling|setting flag|switching|removing profile|would remove|unpacking)" err
    grep -E "^warning: (selector|name coll|skipping dang)|has invalid meta" err | sed -E "s/'[^']*-user-environment/'ENV/"
    grep -E "maybe you meant|^ {7}[a-z]+$" err; sed -nE 's,^ +"(/nix/store/[^/]*)/.*,  conflict: \1,p' err; cat out; } | sed -E "s,$d,D,g;s/^( +[0-9]+   )[0-9-]+ [0-9:]+/\1DATE/"
  [ $rc = 0 ] || echo "exit $rc"
}
t() { echo "--- $*" | sed "s,$d,D,g;s,$ch,CHANNELS,g"; run "$@"; }
e() { echo "--- nix-env $*" | sed "s,$d,D,g;s,$ch,CHANNELS,g"; run old nix-env -p $p "$@"; }                 # of the profile
f() { echo "--- nix-env -f pkgs.nix $*" | sed "s,$d,D,g"; run old nix-env -p $p -f pkgs.nix "$@"; }          # and with the packages
n() { echo "--- nix $*" | sed "s,$d,D,g"; run new "$@"; }
c() { echo "--- nix-channel $*" | sed "s,$d,D,g;s,$u,U,g"; run old nix-channel "$@" | sed "s,$u,U,g"; }
m() { cat "$root$(readlink ${1:-p}/manifest.nix)"; echo; }
tree() { find ${1:-p}/ -mindepth 1 -printf '%P %l\n' | sort; }
gens() { for l in p-*-link; do [ ! -L $l ] || echo "$l $(basename "$(readlink $l)")"; done; }
reset() { rm -f p p-*-link; }

cat > pkgs.nix <<'F'
{ v ? "1.0", x ? "dflt" }:
let mk = name: meta: a: derivation ({ inherit name; system = "x86_64-linux"; builder = "/bin/sh"; PATH = "/bin"; outputs = [ "out" ];
  args = [ "-e" "-c" "for o in $outputs; do eval p=\\$$o; mkdir -p $p/bin $p/share/$o; echo \"echo $name $o\" > $p/bin/\${prog:-prog}-$o; chmod +x $p/bin/*; echo $name > $p/share/$o/\${prog:-prog}; done" ]; } // a) // { inherit meta; };
in rec {
  foo = mk "foo-${v}" { description = "A foo"; } { prog = "foo"; };
  foo2 = mk "foo-2.0" { description = "Another foo"; } { prog = "foo"; };
  foo10 = mk "foo-2.0pre1" { } { prog = "foo"; };
  foo3 = mk "foo-3.0" { priority = 3; } { prog = "foo"; };
  bar = mk "bar-0.1" { outputsToInstall = [ "out" "man" ]; longDescription = ''
    A "long" <text>
  ''; list = [ "a" "b" ]; platforms = [ "x86_64-linux" ]; } { prog = "bar"; outputs = [ "out" "dev" "man" ]; };
  baz = mk "baz" { broken = false; n = 5; } { prog = "baz"; };
  sub = { recurseForDerivations = true; qux = mk "qux-1" { license = { free = true; }; } { prog = "qux"; }; };
  hidden = { h = mk "hidden-1" { } { }; };
  arm = mk "arm-1" { } { system = "aarch64-linux"; };
  clash = mk "clash-1" { } { prog = "foo"; };
  arg = mk "arg-${x}" { } { prog = "arg"; };
  alias = foo; thrown = throw "no"; unfree = assert false; foo; "odd.name" = baz;
}
F
cat > more.nix <<'F'
let d = name: a: derivation ({ inherit name; system = "x86_64-linux"; builder = "/bin/sh"; PATH = "/bin"; args = [ "-c" "mkdir $out; echo $name > $out/$name" ]; } // a);
  e = name: script: derivation { inherit name; system = "x86_64-linux"; builder = "/bin/sh"; PATH = "/bin"; args = [ "-e" "-c" "mkdir -p $out; cd $out; ${script}" ]; };
  two = name: meta: derivation { inherit name; system = "x86_64-linux"; builder = "/bin/sh"; PATH = "/bin"; outputs = [ "b" "a" ]; args = [ "-c" "mkdir $b $a; echo > $b/b; echo > $a/a" ]; } // meta;
in {
  s1 = d "sy-2" { system = "aarch64-linux"; }; s2 = d "sy-1" { };
  k1 = d "k-1" { }; k3 = d "k-3" { }; k2 = d "k-2" { }; ka = d "k-0" { }; k4 = d "k-2.5" { }; k9 = { x = d "k-9" { }; };
  j1 = d "jz-1" { }; j2 = d "j-1" { }; j3 = d "ja-1" { };
  l = { recurseForDerivations = true; list = [ (d "l-1" { }) ]; }; fl = d "fl-1" { } // { meta = { a = 1.5; b = 1.0; c = 1.0e30; "with space" = "\${x}$y\t\r"; inh = [ 1 [ 2 ] { q = 1; } ]; bad = null;
    sub.f = x: x; neg = -1; e = [ ]; es = { }; p = ./.; ctx = "${d "x" { }}"; "or" = 1; "if" = 2; drv = d "x" { }; }; };
  e1 = e "e1" "mkdir -p share/a log nix-support lib/info; echo 1 > share/log; echo > log/f; echo > nix-support/x; echo > lib/info/dir; echo > lib/perllocal.pod; echo > share/a/q; echo > propagated-build-inputs; echo > manifest.nix; echo > manifest.json; ln -s /none dang; ln -s share sh";
  e2 = e "e2" "mkdir -p share/b log lib/info share/nix-support; echo 1 > share/log; echo > log/g; echo > lib/info/dir; echo > lib/perllocal.pod; echo > share/nix-support/f; ln -s /none dang; echo > .hidden; mkdir empty";
  e3 = e "e3" "echo > share"; e4 = e "e4" "mkdir -p share/a sh; echo > sh/n; echo > share/manifest.nix; echo > share/xlog"; e5 = e "e5" "mkdir -p share/a/q";
  e6 = e "e6" "mkdir nix-support bin; echo > bin/e6; echo ${d "prop" { }} ${e "prop2" "mkdir nix-support; echo ${d "prop3" { }} > nix-support/propagated-user-env-packages; echo > prop"} > nix-support/propagated-user-env-packages";
  e7 = e "e7" "echo hi > ff"; e8 = e "e8" "echo hi > ff" // { meta.priority = 9; }; e9 = e "e9" "true" // { meta.priority = "zz"; }; e10 = e "e10" "echo hi > ff";
  o1 = two "o1" { meta.outputsToInstall = [ "b" "nope" ]; }; o2 = two "o2" { meta.outputsToInstall = [ ]; };
  o3 = let o = two "o3" { }; in o // { b = o.b // { outputSpecified = true; }; };
  act = d "act" { } // { meta = { active = true; priority = 7; }; }; act2 = d "act2" { } // { meta = { active = "false"; priority = "-3"; }; };
  keep = d "keep-1" { } // { meta.keep = true; }; keep2 = d "keep-2" { }; fail = e "fail" "exit 3"; }
F

echo "=== queries"
q() { f -qa "$@"; }
q; q foo; q 'foo.*'; q foo-1.0; q fo; q nope; q foo nope; q '*'; q '('; q -A foo; q -A sub; q -A foo -A sub; q -A nope; q -P; q --drv-path baz; q --json 'a.*' sub qux; q --json 'a.*' qux; q --json --meta foo-1.0 bar
q --xml 'a.*'; q --xml --meta 'ba.*' foo-3.0; q --xml --out-path --drv-path foo-1.0; q --json --out-path --drv-path bar; q --out-path bar; q --system-filter aarch64-linux; q --system --description
q -s nope; q --no-name -P baz; f -qaPA sub; q --arg v '"7"' foo; q --argstr x y arg; f -q -P; q --bogus; f -q; f -q nope; q -b baz
e -f more.nix -qaP; e -f more.nix -qa --json --meta fl; e -f more.nix -qa --xml --meta fl

echo "=== install"
f -i foo; readlink -f p | sed 's,.*/,,'; m; tree; f -i foo; gens; f -i foo-1.0; m; gens; f -iA bar baz sub.qux; m; e -q; e -q 'b.*'; e -q nope; e -q --out-path --system --drv-path --description; e -q --json --meta --out-path; e -q --xml --meta --drv-path
f -qa -s 'foo.*' baz; f -qa -c; f -q -c; f -q -s; f -qa --xml -s -c --description foo-1.0 clash; f -iA bar.dev; m; f -i nope; f -iA nope; f -iA foo.nope; f -i fo; f -i foo --dry-run; f -i --bogus; f -i arm; e -q; reset
f -i foo-1.0 --argstr x 1; f -P -i foo-2.0pre1; f --preserve-installed -i baz; e -q; f -r -i baz; e -q; f -i baz foo --remove-all --dry-run; f -E -i 'f: (f { v = "9"; }).foo'; e -iE '_: 5'; f -i foo foo; e -q; reset
o=$(old nix-build pkgs.nix -A baz --no-out-link 2>/dev/null) dr=$(old nix-instantiate pkgs.nix -A bar 2>/dev/null); e -i $o; m; e -q --system; e -i $dr; m; e -i /etc/passwd; e -i /nix/store/none; e -e $o; e -q; reset
f -iA foo bar; t old nix-env -p $d/p2 -i --from-profile $p foo; t old nix-env -p $d/p2 -q; t old nix-env -p $d/p2 -i --from-profile $p nope; t old nix-env -p $d/p2 -i --from-profile $d/none x; reset

echo "=== selection"
g() { e -f more.nix "$@"; }
g -i --dry-run '(k|j).*'; g -i '(j|k).*'; e -q; g -i --dry-run j k 'j.*'; g -q -c; g -qa -c 'k.*'; g -u; reset; g -iA k1; g -q -c; g -u; g -u --leq; g -u --eq; g -u --always; reset
g -iA k9.x; g -q -c; g -u --leq; g -u --always; reset; g -iA s2; g -u --dry-run; reset; g -iA keep; g -u; g -iA keep2; reset

echo "=== upgrade, remove"
f -iA foo bar; f -u; m; f -u foo; f -uA foo3; f -uA foo3 --leq; f -uA foo3 --always; e -q; f -u nope; f -u bar; f -u --lt --eq; e -q; gens
e -e foo; e -e foo; e -e 'b.*' nope; m; e --uninstall; f -iA foo; e -e '*' ; e -q; reset; e -e x; gens; reset

echo "=== flags"
f -iA foo bar baz; e --set-flag priority 3 foo; m; e --set-flag active false bar; m; ls p/bin; e -q; e --set-flag keep true foo; f -u; f -iA foo2; e -q; e --set-flag keep false foo; e -q; e --set-flag priority x foo; gens
e --set-flag nosuch 1 foo; m; e --set-flag priority 3; e --set-flag priority; e --set-flag; e --set-flag active true nope; e --set-flag active true bar; ls p/bin; e --set-flag active xx bar baz; m; reset

echo "=== generations"
for a in foo bar baz foo2; do f -iA $a > /dev/null; done; e --list-generations; e --rollback; e --list-generations; e -G 3; e --switch-generation 99; e --switch-generation x; e --rollback --dry-run; e --list-generations; for i in 1 2 3; do e --rollback; done
e -G 4; e --delete-generations 1; e --delete-generations 77; e --delete-generations 4; e --delete-generations 4 3; e --list-generations; f -iA foo > /dev/null; f -iA baz > /dev/null; e --rollback; e --delete-generations +2 --dry-run; e --delete-generations +2; e --list-generations
for a in +0 +x 0d xd foo 3d; do e --delete-generations $a; done; e --delete-generations; e --delete-generations old --dry-run; e --delete-generations old; e --list-generations; e --list-generations x; e --rollback x; e --delete-generations old 2; reset; e --list-generations; e --rollback; e --delete-generations old; e -G 1
for i in 1 2 3; do f --set -A foo; f --set -A bar; done > /dev/null; for i in 1 2 3 4 5; do touch -h -d "$((12-i*2)) days ago" p-$i-link; done; e --delete-generations 7d --dry-run; e --delete-generations 7d; gens; e -G 5; e --delete-generations 1d; gens; reset

echo "=== set"
f --set -A foo; e -q; gens; f --set foo; gens; f --set -A bar.dev; gens; f --set bar baz; f --set; e --set $o; f --set -A baz --dry-run; f --set nope; f -iA foo; e -q; e --set $dr; gens; reset

echo "=== the tree"
for a in "e1 e2" "e1 e3" "e1 e4" "e1 e5" e6 "e7 e8" e9 "e7 e10" e1 o1 "o2 o3" o3.b act2 act fl fail; do g -iA $a; [ ! -L p ] || { tree; m; }; reset; done
f -iA foo; f -iA clash; e -q; f -iA clash foo3; tree; reset

echo "=== usage"
e; e -i -q; e --bogus; e -q --lt; e foo; e -u -r; e -e --from-profile x; e --set-flag; e --switch-profile; e --switch-profile a b; echo hi > file; t old nix-env -p $d/file -f pkgs.nix -iA foo; cat file; t old nix-env -p $d/no/such -f pkgs.nix -iA foo | tail -1; [ ! -e no ] && echo none
export NIX_PROFILE=$p; t old nix-env -f pkgs.nix -iA foo; t old nix-env -q; unset NIX_PROFILE; reset

echo "=== nix profile"
P="--profile $p"; j() { sed -E 's/"(originalUrl|url|attrPath)":"[^"]*",?//g' $root/$(readlink -f p | sed "s,^$root,,")/manifest.json | tr , '\n' | grep -E 'active|priority|/nix/store' | sed 's/"elements"://'; }
f -iA foo baz; n profile list --json $P; e --set-flag priority 7 foo; n profile add -f pkgs.nix sub.qux $P; j; e --list-generations; f -iA foo; e -q; e -u; e -e baz; e --set-flag priority 3 baz; e --rollback; e -q; n profile rollback $P
n profile remove foo $P; j; n profile rollback $P; n profile rollback --to 1 $P; n profile rollback --to 9 $P; n profile wipe-history --dry-run $P; n profile wipe-history --older-than 1d $P; n profile wipe-history --older-than 0d $P; n profile wipe-history $P; gens; reset
f --set -A foo; n profile list $P; n profile add -f pkgs.nix baz $P; j; reset

echo "=== nix build --profile"
b="-f pkgs.nix $P"; n build $b foo; n build $b foo; n build $b foo2 --no-link; n build $b bar --no-link; n build $b foo baz; n build $b 'bar^dev' --dry-run; gens; for l in result*; do echo "$l $(basename "$(readlink $l)")"; done; rm result*; reset
for a in "shell -c true" "run" "eval" ; do n $a --profile x -f pkgs.nix foo; done

echo "=== expressions of a directory"
mkdir -p x/sub/deep x/dir x/empty; cp more.nix x/dir/default.nix; for a in a.nix sub/b.nix sub/deep/c.nix sub/a.nix manifest.nix .dot.nix other; do echo "{ in-$(basename $a .nix) = derivation { name = \"$(basename $a .nix)-1\"; system = \"s\"; builder = \"b\"; }; }" > x/$a; done; ln -s /none x/dangling.nix
t old nix-env -f x -qaP '[a-z]' '.*other'; t old nix-env -f x -qaP 'j.*'; cp -r x/. home/.nix-defexpr; t old nix-env -qaP a 'j.*'; rm -r home/.nix-defexpr/*; echo '{ q = derivation { name = "q-1"; system = "s"; builder = "b"; }; }' > home/.nix-defexpr/default.nix; t old nix-env -qaP
t old nix-env -f '<w>' -I w=$d/pkgs.nix -qa foo; t old nix-env -f $d/none -qa; rm -r "$d/home/.nix-defexpr"

echo "=== nix-channel"
mkdir -p srv/nixexprs srv/chan srv/rel-1.2.3 srv/bad srv/two/a srv/b2; cp pkgs.nix srv/nixexprs/default.nix; touch srv/two/b; ar() { tar --sort=name --mtime=@1 --owner=0 --group=0 --numeric-owner "$@"; }
ar -cJf srv/chan/nixexprs.tar.xz -C srv nixexprs; cp srv/chan/nixexprs.tar.xz srv/rel-1.2.3; cp srv/chan/nixexprs.tar.xz srv/b2/foo.tar.xz; ar -cJf srv/two/nixexprs.tar.xz -C srv/two a b; ar -cJf srv/bad/nixexprs.tar.xz -C srv/nixexprs default.nix; ar -cjf srv/b2/nixexprs.tar.bz2 -C srv nixexprs
python3 -uc 'import http.server
class H(http.server.SimpleHTTPRequestHandler):
  def do_GET(s):
    if s.path == "/to": s.send_response(302); s.send_header("Location", "/rel-1.2.3"); s.end_headers()
    elif s.path in ("/rel-1.2.3", "/b2"): s.send_response(200); s.end_headers()
    else: super().do_GET()
  def log_message(s, *a): pass
h = http.server.ThreadingHTTPServer(("127.0.0.1", 0), lambda *a: H(*a, directory="srv")); print(h.server_port); h.serve_forever()' > port & server=$!
until [ -e port ]; do sleep 0.05; done; until u=http://127.0.0.1:$(cat port); [ "$u" != http://127.0.0.1: ]; do sleep 0.05; done
s=file://$d/srv; chan() { local l; l=$(readlink $root$ch); echo $root$(readlink $root${ch%/*}/$l); }; h() { run old nix-env -p $ch -q --out-path; ls $(chan); }
c --list; c --add $s/chan one; c --add $u/to two; c --add $u/b2/; c --add $s/b2/foo.tar.xz z-1; c --add $s/nixos-unstable; c --add $s/x-stable; c --list; sed "s,$d,D,g;s,$u,U,g" home/.nix-channels; c --remove nixos; c --remove x; c --remove nope
c --update; h; m $(chan); c --update; c --list-generations; t old nix-env -qaP foo-1.0; t old nix-env -p $p -iA two.bar; t old nix-env -p $p -q; reset; t old nix-instantiate --find-file one; t old nix-build '<z-1>' -A baz --no-out-link; t old nix-instantiate --eval -E 'import <two> { } ? foo'; t new eval --impure --expr 'import <b2> { } ? foo'
c --remove two; h; c --update one; h; c --add $s/b2/foo.tar.xz two; c --update two; h; c --list-generations; c --rollback; h; c --rollback 1; c --rollback 9; c --update; c --add $s/bad; c --update bad; h; c --remove bad; c --add $s/two; c --update; c --remove two; c --add $s/none; c --update none; c --remove none
c --add; c; c --bogus; c --remove; c --list x; c --add $s/one ../x; c --add $s/one 'a b'; c --add foo:bar q; printf '# c\n%s/chan  sp   \n%s/chan/\n\n' $s $s > home/.nix-channels; c --list; c --update; h; rm home/.nix-channels; c --update; h
kill $server
