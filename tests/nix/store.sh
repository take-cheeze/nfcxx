#!/usr/bin/env bash
# The low-level old commands: nix-store, nix-hash, nix-copy-closure, nix-instantiate --parse and --xml, nix-prefetch-url -A, and Git's hashes
# (docs/notes/nix.md, "The old commands"): store.sh NFCNIX prints what they give, and store.sh alone what stock Nix does, which is
# store.expected. Run it in a new, empty directory, with the
# sandbox-paths of run.sh in NIX_CONFIG. Stock Nix gets a /nix of its own in a mount namespace (this needs root): the
# machine's store and database are not touched.
d=$PWD here=$(cd "$(dirname "$0")" && pwd)
if [ $# = 0 ] && [ -z "${IN_NS:-}" ]; then exec env IN_NS=1 unshare -m "$here/store.sh"; fi
export NIX_CONFIG="${NIX_CONFIG:-}
extra-experimental-features = nix-command git-hashing
substituters ="
unset NIX_PATH
if [ $# = 0 ]; then
  mount --make-rprivate / || exit 1
  nix=$(readlink -f /nix/var/nix/profiles/default/bin/nix); bin=${nix%/nix}
  own=$("$bin/nix-store" --store local -qR "${bin%/bin}") || exit 1
  mkdir -p root/nix/store root/nix/var/nix host
  mount --bind /nix/store host; mount --bind root/nix /nix
  for p in $own; do
    if [ -d "host/${p##*/}" ]; then mkdir "$p"; else touch "$p"; fi
    mount --bind "host/${p##*/}" "$p" || exit 1
  done
  export PATH=$bin:$PATH NIX_REMOTE=local NIX_CONFIG="$NIX_CONFIG
build-users-group ="
  nix() { command nix "$@"; }; old() { "$@"; }; R=/nix/store; there="NIX_REMOTE=local?root=$d/other"; server=$bin/nix-store
else
  tool=$1; nix() { "$tool" "$@"; }; old() { "$tool" "$@"; }
  export NFCXX_NIX_STORE=$d/store; R=$NFCXX_NIX_STORE/nix/store there="NFCXX_NIX_STORE=$d/other"; server=$d/bin/nix-store
fi
err=err
# what a command prints (errors: whether there is one), and its exit code
t() {
  local o rc; echo "--- $*" | sed "s,$d,D,g"
  o=$("$@" 2>$err); rc=$?
  [ -z "$o" ] || sed "s,$d,D,g" <<<"$o"
  [ $rc = 0 ] || echo "exit $rc"
}
s() { old nix-store "$@"; }
S() { t old nix-store "$@"; }
said() { grep -q "$1" $err && echo "said: $1" || { echo "not said: $1"; [ -z "${DEBUG:-}" ] || cat $err; }; }
le() { local i x; for x; do for i in 0 8 16 24 32 40 48 56; do printf "\\x$(printf %x $((x >> i & 255)))"; done; done; }

sh() { echo "derivation { name = \"$1\"; system = \"x86_64-linux\"; builder = \"/bin/sh\"; args = [ \"-c\" \"$2\" ]; $3 }"; }
B() { t old nix-build --no-out-link "$@"; }

mkdir dir dir/e; echo x > dir/x; chmod +x dir/x; ln -s nowhere dir/l; echo content > f1; echo 5 > five
h=$(old nix-hash --flat --type sha256 f1)
cat > b.nix <<'F'
let mk = name: attrs: derivation ({ inherit name; system = "x86_64-linux"; builder = "/bin/sh"; outputs = [ "out" ];
  args = [ "-c" "for o in $outputs; do eval echo \"$name $dep\" \">\\$$o\"; done" ]; } // attrs);
in rec { a = mk "a" { }; b = mk "b-1.0" { outputs = [ "out" "dev" ]; dep = a; }; c = mk "c" { dep = b.dev; two = a; q = "it's\n"; };
  l1 = mk "l1" { }; l2 = mk "l2" { dep = l1; }; mid = mk "mid" { dep = "${l1} ${l2}"; }; top = mk "top" { dep = "${mid} ${l2} ${l1} ${a}"; }; }
F
echo "=== queries"
c=$(old nix-build b.nix -A c -o c 2>err); top=$(old nix-build b.nix -A top --no-out-link 2>err)
a=$(old nix-build b.nix -A a --no-out-link 2>err); b=$(old nix-build b.nix -A b --no-out-link 2>err); dev=$(old nix-build b.nix -A b.dev --no-out-link 2>err | tail -1)
drv=$(s -q --deriver $c) bdrv=$(s -q --deriver $b)
S -q --tree $top; S -q --tree $top $c $a; S -q --tree $drv; S -q --graph $top; S -q --graph -u $drv; S -q --graphml $c $drv
S -q --valid-derivers $c $dev; S -q --valid-derivers $drv; S -q --resolve c; S -q --binding q $drv; S -q -b name $c; S --requisites -q --include-outputs $drv | sort
S -q --references --include-outputs $c; S -q; S -q --tree --graph $c; S -q -d nope; S -q --bogus $c; S -q -u --hash $drv; S -q --roots $c | sort
S -q --roots $a; S -q --roots $top; S --gc --print-roots | grep -v proc; S --gc --print-live | grep -v '\.drv$'; S --gc --print-dead | grep -e -l1 -e -top | grep -v '\.drv$'
S --gc --print-live --max-freed 1; S --gc x; echo "$a $c" > in; S -q --size --stdin < in; S -r $drv --no-output; S -r $c --dry-run
x=/nix/store/00000000000000000000000000000000-x; S -r $x; S -r --ignore-unknown $x; S --check-validity $a $c; S --check-validity $a $x; S --check-validity --print-invalid $x $a
S --print-env $drv; S --print-env $bdrv; S --print-env $c; S --init; S --list; S --query-failed-paths; S --verify --gc

{ # at the same time as what follows, and printed at the end
err=err2
echo "=== nix-hash"
H() { t old nix-hash "$@"; }
H f1; H f1 dir; H --flat f1; H --type sha256 dir; H --type sha256 --base32 dir; H --type sha512 --base64 --flat f1; H --type sha1 --sri f1; H --type sha256 --truncate f1
H --type sha512 --truncate --base32 f1; H --type sha1 --truncate f1; H --flat dir; H nope; H --type sha3 f1; H --bogus f1; H
for f in base16 base32 base64 sri; do H --type sha256 --to-$f $h; H --to-$f sha256-$(old nix-hash --type sha256 --to-base64 $h); done; H --to-base32 $h; H --to-base16 --type sha1 $h; H --to-sri --type md5 zz

echo "=== nix-instantiate --parse"
while IFS= read -r l; do t old nix-instantiate --parse -E "$(echo -e "${l//\\/\\\\}")"; done <<'F'
f a b (g c) d
a |> f x
{ a, b ? 1, ... }@c: y: a + b * 2 - 3 / 4
f: a: b: c: d: { }: { ... }: d@{ x }: -x
F
while IFS= read -r l; do t old nix-instantiate --parse -E "a: b: c: d: e: f: g: q: x: y: z: $l"; done <<'F'
f a b (g c) d
{ a, b ? 1, ... }@c: y: a + b * 2 - 3 / 4
{ }: { ... }: d@{ x }: -x
with x; assert a; if !a -> b || c && d == e != f then 1.5 else 1.0e10
with x; assert a; if !a -> b || c && d == e then 1.5 else 1.0e10
rec { inherit c b; inherit (q) n m; a.b.c = 1; a.b.d = "x"; "b c" = 2; "if" = 3; "${x}y" = 4; ${z} = 5; a-b = 6; or = 7; }
let b = 1; a = b; inherit (a) x; in [ a (f b) [ ] { } "s" ]
let { a = 1; body = a; }
a.b."c d".${e} or f a.b ? c.d
"a\n\t\"\\ \${x} $ ${a}b${"c"}"
"${a}"
a < b
[ (a <= b) (a > b) (a >= b) (a // b // c) (a ++ b ++ c) ]
/a/b + ./x
./a/${b}/c
<a/b>
https://example.org/x
nope
1 +
{ a = 1; a = 2; }
F
cat > p.nix <<'F'
# a comment
{ x }: x.y + ''
  two
    lines ${x}
''
F
P() { t old nix-instantiate --parse "$@"; }
P b.nix p.nix; P - < p.nix; P '<p/p.nix>' -I p=$d; P nope.nix
echo "=== nix-instantiate --xml"
cat > x.nix <<'F'
{ i = 1; f = 1.5; s = "a<b>&\"c\"\nd"; n = null; t = true; p = /x/y; l = [ 1 (1 + 1) ]; e = { }; lazy = 1 + 1; id = x: x;
  g = { b, a ? 1, ... }@all: a; h = { z }: z; k = { ... }: 1; prim = builtins.add; "odd name" = [ { } ]; d = (import ./b.nix).a; d2 = (import ./b.nix).a; }
F
X() { t old nix-instantiate --eval "$@"; }
X --xml x.nix -A i; X --xml x.nix -A g; X --xml x.nix -A g --no-location; X --xml x.nix -A lazy; X --xml -E '{ a = 1; b = 1 + 1; c = x: { y = x; }; }'
X --xml --strict -E '{ a = 1; b = [ (1 + 1) ]; c = "x" + "y"; }'; X --xml --strict --no-location x.nix; X --xml --json -E '{ a = 1; }'; X --xml --raw -E '"x"'; X --xml -E 'throw "x"'
t nix eval --impure --raw --expr 'builtins.toXML (removeAttrs (import ./x.nix) [ "d" "d2" ])'
echo "=== more options"
X -E 1 --timeout 5 --no-sandbox --keep-derivations --max-silent-time 3 --log-format raw; X -E 1 --timeout; X --bogus -E 1
t old nix-instantiate --dry-run b.nix -A a; t old nix-instantiate --parse-only -E 1; t old nix-instantiate --eval-only -E 1; X -E '{ x }: x' --arg-from-file x five
B -E "$(sh t1 'while :; do :; done')" --timeout 1; said "timed out after 1 seconds"; B -E "$(sh t2 'echo a; while :; do :; done')" --max-silent-time 1; said "timed out after 1 seconds"
B -E "$(sh t3 'while :; do echo 1234567890123456789012345678901234567890; done')" --max-build-log-size 200; B -E "$(sh t4 'exit 3')"
up=$(sh t5 'read x < /proc/uptime; echo $x > $out'); B -E "$up"; sleep 0.02; B -E "$up" --check
} > later 2>&1 &

echo "=== export, import"
s --export $(s -qR $c) > exp; wc -c < exp; cksum < exp; s --export $a $a | cksum
at() { local o=$1; shift; env "${there/other/$o}" ${tool:+"$tool"} nix-store "$@"; }   # in another store
t at other --import < exp; t at other --import < exp; t at other -q --references $c; t at other -q --deriver $c; t at other --verify-path $c $dev
s --export $c > one; t at o1 --import < one; said "is not valid"
head -c 900 exp > trunc; t at o2 --import < trunc; said "unexpected end-of-file"; t at o2 --import < b.nix; t at o2 --import < /dev/null
s --export $a | sed 's,/nix/store/\(.*\)-a,/nix/stare/\1-a,' > bad; t at o3 --import < bad
{ le 1; s --dump b.nix; le 7; } > bad; t at o3 --import < bad
echo "=== dump, restore"
s --dump dir > nar; cksum < nar; S --restore back < nar; (cd back && find . -printf '%P %y %m %l\n' | sort); S --restore back < nar; S --restore back2 < f1
S --restore < nar; head -c 200 nar | S --restore back3; S --dump | grep exit; S --dump nope | grep exit
echo "=== fixed"
S --add f1 dir; S --add-fixed sha256 f1 b.nix; S --add-fixed --recursive sha1 dir f1; S --add-fixed sha256 dir; S --add-fixed sha3 f1; S --add-fixed sha256; S --add-fixed md5 nope
S --print-fixed-path sha256 $h f1; S --print-fixed-path --recursive sha256 $h f1; S --print-fixed-path sha256 $(old nix-hash --to-sri --type sha256 $h) f1
S --print-fixed-path sha1 $h f1; S --print-fixed-path sha256 $h; S --print-fixed-path sha256 $h 'a b'; S --print-fixed-path --recursive md5 $(old nix-hash f1) x
echo "=== databases"
S --dump-db $a $c $drv; s --dump-db > db; grep -c '^/.*-c$' db
new=/nix/store/11111111111111111111111111111111-new n=$R/11111111111111111111111111111111-new
printf '%s\n\n0\n' $new > reg; S --register-validity < reg; echo hi > $n; chmod 666 $n
S --register-validity < reg; S --dump-db $new; stat -c '%a %Y' $n
printf '%s\n%s\n1\n%s\n' $new "$drv" $a > reg; S --register-validity < reg; S -q --references $new; S --register-validity --reregister < reg; S -q --references $new; S -q --deriver $new
printf '%s\n%s\n77\n\n2\n%s\n%s\n' $new $h $c $new > reg; S --register-validity --reregister --hash-given < reg; S --dump-db $new
printf '%s\n%s\n78\n\n0\n' $new $h > reg; S --load-db < reg; S --dump-db $new
for r in "" "$new\n\nx\n" "$new\n\n1\nnope\n" "$new\n\n1\n/nix/store/22222222222222222222222222222222-no\n" "/etc/passwd\n\n0\n"; do printf "$r" | S --register-validity --reregister; done
printf "$new\nzz\n5\n\n0\n" | S --load-db
echo "=== verify"
S --verify-path $new; said "was modified"; S --verify-path $a $c; S --verify-path; S --verify-path nope; S --repair-path $new; S --delete $new; S --verify; S --verify --check-contents; S --verify $a
hurt() { local f=$R/${1##*/}; chmod u+w $f; echo bad > $f; chmod a-w $f; }
hurt $a; S --verify-path $a $c; said "was modified"; S --verify; S --verify --check-contents; s --export $a 2>err >/dev/null; said "has changed"; S -r $a
S --repair-path $a; S --verify-path $a; cat $R/${a##*/}; hurt $c; S --verify --check-contents --repair; S --verify-path $c; cat $R/${c##*/}
hurt $c; S -r --repair $drv; S --verify-path $c; hurt $c; t old nix-build b.nix -A c --no-out-link --repair; S --verify-path $c
mkdir away; mv $R/${c##*/} away/; S --verify; S --check-validity $c; said "is not valid"; mv $R/${a##*/} away/; S --verify; S --verify --repair; cat $R/${a##*/}; S --optimise x
echo "=== keys"
S --generate-binary-cache-key k-1 sec pub; stat -c '%a %s %n' sec pub; cut -d: -f1 sec pub; S --generate-binary-cache-key k sec
nix store sign -k sec $a 2>err; [ -n "$(nix path-info --sigs $a 2>err | grep k-1:)" ] && echo signed

echo "=== nix-prefetch-url -A, mirror://"
tar --sort=name --mtime=@1 --owner=0 --group=0 --mode=u=rwX,go=rX -cf dir.tar dir
mkdir -p np/pkgs/build-support/fetchurl; echo "{ m = [ \"file://$d/\" ]; none = [ ]; }" > np/pkgs/build-support/fetchurl/mirrors.nix; echo '{ }' > np/default.nix
cat > pf.nix <<F
{ y ? "f1" }: { a = { urls = [ ("file://$d/" + y) "x" ]; outputHashMode = "flat"; name = "other"; }; b = { urls = [ "mirror://m/dir.tar" ]; outputHashMode = "recursive"; name = "b"; };
  none = { urls = [ ]; outputHashMode = "flat"; name = "n"; }; no = { x = 1; }; }
F
U() { t old nix-prefetch-url --print-path -I nixpkgs=$d/np "$@"; }
U -A a pf.nix; U -A a pf.nix $h; U -A a pf.nix --argstr y five; U -A a pf.nix --name nn; U -A b pf.nix; U -A none pf.nix; U -A no pf.nix; U -A zz pf.nix; U -A a
U mirror://m/f1; U mirror://m/f1 $h; U mirror://zz/f1; U mirror://m; U mirror://none/f1; U mirror://m/nope

echo "=== Git's hashes"
mkdir -p g/sub/deep g/sub.x g/empty; echo a > g/sub/a; echo b > g/sub.x/b; echo c > g/sub-c; echo '#!' > g/run; chmod +x g/run; ln -s run g/link; : > g/nothing
G() { t nix hash path --mode "$@"; }
for p in f1 g g/run g/link g/empty; do G git --algo sha1 $p; done; G git g; G git --algo sha1 --base16 g; G flat --algo sha1 f1; G nar f1; G x f1; G git f1 --option experimental-features nix-command
G() { t nix store add --mode git "$@"; }
G --hash-algo sha1 g; G g; G --hash-algo md5 f1; G --hash-algo sha1 -n x --dry-run f1; G f1 --option experimental-features nix-command
g=$(nix store add --mode git --hash-algo sha1 g 2>err); nix path-info --json $g 2>err | grep -o '"ca":"[^"]*"'; S --verify-path $g; s --export $g | cksum
gh=$(nix hash path --mode git --algo sha1 f1) tree=$(nix hash path --mode git --algo sha1 g)
fix() { sh "$1" 'echo content > $out' "outputHashMode = \"$2\"; $3"; }
B -E "$(fix g1 git "outputHash = \"$gh\";")"; B -E "$(fix g2 git "outputHashAlgo = \"sha1\"; outputHash = \"${gh#sha1-}\";")"; B -E "$(fix g1 foo "outputHash = \"$gh\";")"
B -E "$(fix g3 git "outputHash = \"$tree\";")"; said "hash mismatch"; B -E "$(fix g4 git "outputHashAlgo = \"md5\"; outputHash = \"$(old nix-hash f1)\";")"
i=$(fix g1 git "outputHash = \"$gh\";"); t old nix-instantiate -E "$i" --option experimental-features ''
nix derivation show $(old nix-instantiate -E "$i" 2>err) 2>err | grep -A6 '"outputs"' | tr -d ' \n'; echo

echo "=== nix-copy-closure"
mkdir bin; [ -z "${tool:-}" ] || ln -s "$tool" bin/nix-store
cat > bin/ssh <<F
#!/usr/bin/env bash
[ "\$1" != -O ] || exit 255
case "\$*" in *"-oLocalCommand=echo started"*) echo started;; esac
to=\$1; while [ "\$1" != -- ]; do shift; done; shift
${tool:+to=\$1; shift}
[ \$to = host ] || exit 255
exec env "${there/other/far}" PATH=${server%/*}:\$PATH sh -c "\$*"
F
chmod +x bin/ssh; export PATH=$d/bin:$PATH
C() { t old nix-copy-closure "$@"; }
s -r $drv >/dev/null 2>err; ln -s $c c2
C host $c; t at far --check-validity $c $dev $a; t at far --verify-path $c; C --to host --include-outputs $drv; t at far -q --include-outputs --requisites $drv | grep -v "b-1.0$";   # stock Nix copies no outputs
 C --to --gzip host $top; t at far -q --size $top
at far --add b.nix 2>err > f; f=$(tail -1 f); C --from host $f; S -q --size $f; C --from host $x; C; C ssh://host $c; C away $top; C host $x; C host; C --to host -s $top; C host c2
wait; cat later
