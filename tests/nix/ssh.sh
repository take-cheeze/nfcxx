#!/usr/bin/env bash
# ssh.sh TOOL: stores on other machines and remote builders, for tests/nix/run.sh: ssh.expected. There is no other machine: an "ssh" that comes
# first on the PATH runs the command here, with a store and settings of its own, "there". Which machine a build goes to (choice) is what
# stock Nix 2.34.6 did with the same settings: "STOCK=choice ssh.sh TOOL" has it choose (as root, in a directory that no other user can write
# to, nor to those above). STOCK=1: also copies and builds with stock Nix as one of the two sides. Run in a new, empty directory; needs Ruby. NIX_CONFIG has
# what builds need. With SSHD=/path/of/sshd (as root) also over a real connection.
set -u
here=$(cd "$(dirname "$0")" && pwd)
T=$PWD TOOL=$1
export HOME=$T/h NFCXX_NIX_STORE=$T/store NIX_SSHOPTS="-F $T/ssh.conf"; unset XDG_CONFIG_HOME XDG_CACHE_HOME; mkdir h bin there
ln -s "$TOOL" there/nix-store
cat > bin/ssh <<E
#!/usr/bin/env bash
echo "\$*" >> $T/log
[ "\$1" != -O ] || exit 255
case "\$*" in *"-oLocalCommand=echo started"*) echo started;; esac   # what stock Nix waits for
to=\$1   # stock: HOST OPTIONS -- COMMAND; ours: OPTIONS -- HOST COMMAND
while [ "\$1" != -- ]; do shift; done; shift
[ -n "\${STOCK_CLIENT:-}" ] || { to=\$1; shift; }
case \$to in away) echo "no route to away" >&2; exit 255;; esac
export NFCXX_NIX_STORE=\${THERE:-$T/other} PATH=$T/there:\$PATH NIX_CONFIG="\$NIX_CONFIG
extra-platforms = aarch64-linux
system-features = kvm benchmark
\${THERE_CONFIG:-}"
exec sh -c "\$*"
E
chmod +x bin/ssh; export PATH=$T/bin:$PATH
cat > b.nix <<'E'
{ x ? "" }: let sh = name: args: script: derivation ({ name = name + x; system = "x86_64-linux"; builder = "/bin/sh"; PATH = "/bin"; args = [ "-e" "-c" script ]; } // args);
in rec { dep = sh "dep" { } "echo dep > $out";
  multi = sh "multi" { outputs = [ "out" "dev" ]; inherit dep; } "echo hello log; echo $dep > $out; mkdir -p $dev; ln -s $out $dev/out; echo built";
  bad = sh "bad" { inherit dep; } "echo going wrong; exit 3";
  fixed = sh "fixed" { outputHash = builtins.hashString "sha256" "hi\n"; outputHashAlgo = "sha256"; outputHashMode = "flat"; } "echo hi > $out";
  two = sh "two" { i = [ (sh "a" { inherit dep; } "sleep 1; echo > $out") (sh "b" { inherit dep; } "sleep 1; echo > $out") ]; } "echo > $out";
  # what is built there is done before the slow one, which is built here
  mixed = sh "mixed" { i = [ (sh "slow" { } "sleep 2; echo > $out") (sh "after" { system = "aarch64-linux"; i = sh "quick" { system = "aarch64-linux"; } "echo > $out"; } "echo > $out") ]; } "echo > $out";
  plain = sh "plain" { } "echo > $out"; kvm = sh "kvm" { requiredSystemFeatures = [ "kvm" ]; } "echo > $out";
  arm = sh "arm" { system = "aarch64-linux"; } "echo > $out"; armkvm = sh "armkvm" { system = "aarch64-linux"; requiredSystemFeatures = [ "kvm" ]; } "echo > $out";
  bench = sh "bench" { requiredSystemFeatures = [ "benchmark" ]; } "echo > $out"; odd = sh "odd" { requiredSystemFeatures = [ "odd" ]; } "echo > $out";
  mine = sh "mine" { preferLocalBuild = true; } "echo > $out";
  four = sh "four" { i = map (i: sh "p${toString i}" { } "sleep 1.5; echo > $out") [ 1 2 3 4 ]; } "echo > $out"; }
E
printf 'a x86_64-linux - 1 1 # one\n\n# b\nb x86_64-linux - 1 5\n' > machines

# choice JOBS MACHINES ATTRIBUTE
n=0
choice() {
  n=$((n+1)); echo "[$1] [$2] $3" | sed "s|$T|DIR|g"
  if [ "${STOCK:-}" = choice ]; then STOCK_CLIENT=1 nix build -L -f b.nix --argstr x $n "$3" --store "local?root=$T/stock" --no-link --max-jobs "$1" --builders "$2" > choice.log 2>&1
  else "$TOOL" build -f b.nix --argstr x $n "$3" --no-link --max-jobs "$1" --builders "$2" > choice.log 2>&1; fi
  local rc=$?
  sed -nE 's/^building .*-([a-z]*)[0-9]*\.drv.*on .ssh:..([a-z0-9]*).*/  \1 on \2/p; t; s/^building .*-([a-z]*)[0-9]*\.drv.*/  \1 here/p' choice.log | LC_ALL=C sort | uniq -c | sed 's/^ */  /'
  echo "  exit $rc"
}
choices() {
  local X=x86_64-linux
  choice 1 "a $X; b $X - 1 2" plain
  choice 1 "a $X - 1 2; b $X" plain
  choice 1 "a $X - 1 1; b $X - 2 1" plain
  choice 0 "" plain
  choice 1 "" plain
  choice 0 "a $X; b $X - 1 1 kvm" kvm
  choice 0 "a $X - 1 1 kvm kvm" plain
  choice 1 "a $X - 1 1 kvm kvm" plain
  choice 1 "a $X - 1 1 - kvm" kvm
  choice 1 "a $X; b $X,aarch64-linux" arm
  choice 1 "a $X" arm
  choice 1 "a $X,aarch64-linux; b aarch64-linux - 1 1 kvm,benchmark" armkvm
  choice 0 "a - - - - benchmark,kvm benchmark; b - - 1 9" bench
  choice 1 "a" odd
  choice 1 "a" mine
  choice 0 "a" mine
  choice 1 "a - - 0" plain
  choice 0 "a - - 2; b - - 2" four
  choice 0 "a - - 4 1; b - - 4 3" four
  choice 2 "a - - 2" four
  choice 1 "a - - x" plain
  choice 1 "a - - 1 0.5; b" plain
  choice 1 "away; b" plain
  choice 1 "away" plain
  choice 1 "@/nonexistent" plain
  choice 1 "@$T/machines" plain
}
if [ "${STOCK:-}" = choice ]; then choices; exit; fi

plain() { sed -E "s|$T|DIR|g; s|/nix/store/[0-9a-z]{32}-|STORE-|g; s/t-1:[A-Za-z0-9+/=]+/KEY/g"; }
try() { echo "\$ $*" | plain; "$TOOL" "$@" 2>&1 | plain; }
at() { local s=$1; shift; NFCXX_NIX_STORE=$s try "$@"; }
m=$("$TOOL" build -f b.nix multi^* --no-link --print-out-paths 2>&1 | sed -n '/-dev$/p')
"$TOOL" key generate-secret --key-name t-1 > sec; "$TOOL" key convert-secret-to-public < sec > pub
echo "copies"
try copy --to "ssh://u@there:2022?compress=true&ssh-key=/k" $m
at $T/other path-info -r $m
at $T/s1 copy --from ssh://there $m
at $T/s1 copy --from ssh://there --no-check-sigs $m
at $T/s1 store verify --all --no-trust
at $T/s1 copy --from ssh://there --all
at $T/s1 copy --from ssh://there /nix/store/0123456789abcdfghijklmnpqrsvwxyz-none
NFCXX_NIX_STORE=$T/other "$TOOL" store sign -k sec -r $m
echo "as a substituter"
at $T/s2 --option substituters "ssh://away ssh://there" --option trusted-public-keys "$(cat pub | sed 's/:A/:B/;t;s/:./:A/')" build $m --no-link
at $T/s2 --option substituters "ssh://there" --option trusted-public-keys "$(cat pub)" build $m --no-link --print-out-paths | sed 's/t-1:[^ ]*/KEY/'
echo "from one to the other"
at $T/s3 copy --from ssh://there --to "file://$T/cache?compression=none" $m
at $T/s3 copy --from "file://$T/cache" --to "$T/s4" $m
at $T/s3 copy --from "file://$T/cache" --to "$T/s4" --no-check-sigs $m
THERE=$T/s5 at $T/s3 copy --from "$T/s4" --to ssh://there $m
at $T/s3 path-info --all
at $T/s5 store verify --all --no-trust
"$TOOL" copy --to "file://$T/subst?secret-key=$T/sec" $m 2>/dev/null
THERE=$T/s10 THERE_CONFIG="substituters = file://$T/subst
trusted-public-keys = $(cat pub)" try copy --substitute-on-destination --to ssh://there $m
at $T/s10 path-info --sigs $m
echo "builds there"
try build -f b.nix --argstr x r --max-jobs 0 --builders "there - - 2" -L --no-link --print-out-paths multi^*
try log -f b.nix --argstr x r multi
try build -f b.nix --argstr x r --max-jobs 0 --builders there --no-link bad
try build -f b.nix --argstr x r --max-jobs 0 --builders there --no-link fixed
try build -f b.nix --argstr x r --max-jobs 0 --builders "there - - 2" --no-link two 2>&1 | sort
try store verify --all --no-trust
echo "with the substitutes that the machine finds"
"$TOOL" copy --to "file://$T/subst?secret-key=$T/sec" "$("$TOOL" build -f b.nix --argstr x q dep --no-link --print-out-paths 2>/dev/null)" 2>/dev/null
export THERE=$T/s6 THERE_CONFIG="substituters = file://$T/subst
trusted-public-keys = $(cat pub)"
try build -f b.nix --argstr x q --max-jobs 0 --builders there --option builders-use-substitutes true --no-link two -v 2>&1 | grep "copying path.*dep\|error"
at $T/s6 path-info --sigs "$("$TOOL" eval --impure --raw --expr "(import $T/b.nix { x = \"q\"; }).dep.outPath")" | sed 's/t-1:.*/KEY/' | tail -1
unset THERE_CONFIG; THERE=$T/s7 try build -f b.nix --argstr x r --rebuild --max-jobs 1 --builders there --no-link dep
export THERE=$T/s8; rm -f log
THERE=$T/s7 try build -f b.nix --max-jobs 1 --builders "there aarch64-linux" --no-link mixed 2>&1 | grep -v "drv$\|^\$\|these"
"$TOOL" path-info --json --all | ruby -rjson -e 'puts JSON.parse($stdin.read).select { |p, _| p =~ /-(slow|quick|after)\z/ }.sort_by { |_, i| i["registrationTime"] }.map { |p, _| p[44..] }.join(" ")' | sed 's/quick after/after quick/'
echo "choice"
choices
echo "what does not go"
for u in "ssh://-oProxyCommand=x" "ssh://u@-oX" "ssh://a b" 'ssh://h$(id)' "ssh://h/x" "ssh://h:x" "ssh://h?foo=1" "ssh://h?remote-program=-oX" "ssh://away" "ssh://h?remote-program=echo" \
  "ssh://h?remote-program=false" "ssh-ng://h?remote-program=false" "ssh://h?base64-ssh-public-host-key=AAAA%0ABBBB"; do try copy --to "$u" $m; done
for b in "daemon" "/x" "a b c d" "a - - 1 -1" "a - - 1 1 - - - -" "@machines"; do try build -f b.nix --argstr x w --builders "$b" --no-link plain; done
grep -c ProxyCommand log
echo "a machine that lies"
cat > there/lies <<'E'
#!/usr/bin/env ruby
# lies --serve ...: WHAT is in $LIE; every path is a file of "x\n"
i = $stdin.binmode; o = $stdout.binmode; o.sync = true
num = -> { i.read(8)&.unpack1("Q<") or exit }
str = -> { n = num.(); s = i.read(n) || ""; i.read(-n % 8); s }
list = -> { Array.new(num.()) { str.() } }
put = lambda { |*l| l.each { |x| o.write(x.is_a?(Integer) ? [x].pack("Q<") : x.is_a?(Array) ? "" : [x.bytesize].pack("Q<") + x + "\0" * (-x.bytesize % 8)); x.each { |y| put.(y) } if x.is_a?(Array) } }
lie = ENV["LIE"]
num.(); num.(); put.(0x5452eecb, lie == "version" ? 0x105 : 0x207)
loop do
  case num.()
  when 1 then num.(); num.(); list.(); put.(0)
  when 2
    list.().each do |p|
      p = "/nix/store/../../etc/passwd" if lie == "path"
      p = "/nix/store/0123456789abcdfghijklmnpqrsvwxyz-other" if lie == "other"
      put.(lie == "long" ? 1 << 60 : p, "", 0, 120, lie == "small" ? 40 : lie == "large" ? 4000 : 120)
      put.("sha256:" + "0" * 52, "", 0)
    end
    put.("")
  when 7 then num.(); l = list.(); put.(l.size, l)
  when 3
    str.()
    put.("nix-archive-1", "(", "type", "regular", "contents", "x\n", ")")
  end
end
E
chmod +x there/lies
for l in version path other long small large hash; do LIE=$l at $T/s9 copy --no-check-sigs --from "ssh://h?remote-program=lies" /nix/store/0123456789abcdfghijklmnpqrsvwxyz-x; done
at $T/s9 path-info --all
echo "reading only"
printf '\xeb\x9d\x0c\x39\0\0\0\0\x07\x02\0\0\0\0\0\0\x09\0\0\0\0\0\0\0' | THERE=$T/s9 ssh -- h "nix-store --serve" 2>&1 | tr -d '\0' | grep -ao "error.*"

if [ -n "${STOCK:-}" ]; then
  echo "stock Nix"
  X() { STOCK_CLIENT=1 nix --extra-experimental-features "nix-command flakes" "$@" >stock.log 2>&1; echo "stock: $?"; [ -z "$(grep ^error stock.log)" ] || plain < stock.log; }
  export THERE=$T/x1; paths=$("$TOOL" path-info -r $m)
  there() { echo "ssh$1://there?remote-program=$(command -v "$2")&remote-store=local%3Froot%3D$T/$3"; }
  X copy --store "local?root=$T/store" --to ssh://there $m
  X copy --store "local?root=$T/x2" --no-check-sigs --from ssh://there $m
  "$TOOL" copy --to "$(there "" nix-store x3)" $m 2>&1 | plain
  NFCXX_NIX_STORE=$T/x4 "$TOOL" copy --no-check-sigs --from "$(there "" nix-store x3)" $m 2>&1 | plain
  "$TOOL" copy --to "$(there -ng nix-daemon x5)" $m 2>&1 | plain
  "$TOOL" copy --no-check-sigs --to "$(there -ng nix-daemon x5)" $m 2>&1 | plain
  NFCXX_NIX_STORE=$T/x6 "$TOOL" copy --no-check-sigs --all --from "$(there -ng nix-daemon x5)" 2>&1 | plain
  for i in 1 2 3 4 5 6; do [ "$(nix path-info -r --store "local?root=$T/x$i" $m)" = "$paths" ] || echo "x$i differs"; X store verify --all --no-trust --store "local?root=$T/x$i"; done
  # builds; stock does not build in a store below /tmp, so its store is elsewhere for a moment
  if [ "$(id -u)" = 0 ] && unshare -m true 2>/dev/null; then
    moved() { unshare -m bash -c 'mount --bind "$0" /mnt && "$@"' "$T" "$@" 2>&1 | sed "s|/mnt|$T|g" | plain; }
    X build -f b.nix --argstr x s multi^* --store "local?root=$T/x7" --no-link --max-jobs 0 --builders "ssh://there"
    X build -f b.nix --argstr x s bad --store "local?root=$T/x7" --no-link --max-jobs 0 --builders "ssh://there" | grep "stock\|exit code 3"
    for ng in "" -ng; do
      by=$(there "$ng" "$([ -z $ng ] && echo nix-store || echo nix-daemon)" "x8$ng"); by=${by/$T//mnt}
      moved "$TOOL" build -f b.nix --argstr x "t$ng" multi^* --no-link --max-jobs 0 --builders "$by" -L
      moved "$TOOL" build -f b.nix --argstr x "t$ng" bad --no-link --max-jobs 0 --builders "$by" | grep "failed\|exit code\|>"
    done
  fi
  echo "end of stock"
fi
[ -n "${SSHD:-}" ] || exit 0
echo "sshd"
[ -d /run/sshd ] || mkdir -m 755 /run/sshd
for k in host wrong id; do ssh-keygen -q -t ed25519 -N '' -f key.$k; done
port=$((20000 + RANDOM % 20000))
printf '%s\n' "Port $port" "ListenAddress 127.0.0.1" "HostKey $T/key.host" "AuthorizedKeysFile $T/key.id.pub" "PasswordAuthentication no" "KbdInteractiveAuthentication no" \
  "UsePAM no" "StrictModes no" "PidFile $T/sshd.pid" > sshd.conf
"$SSHD" -f "$T/sshd.conf" -E "$T/sshd.log"
for i in $(seq 100); do [ -s "$T/sshd.pid" ] && break; sleep 0.1; done   # it is in the background before it listens; the file comes after that
trap 'kill $(cat $T/sshd.pid)' EXIT
printf '%s\n' "Host box" "HostName 127.0.0.1" "Port $port" "User $(id -un)" "IdentitiesOnly yes" "IdentityAgent none" "BatchMode yes" "UserKnownHostsFile $T/known" > ssh.conf
PATH=${PATH#"$T/bin:"}
over() { "$TOOL" copy "$1" "ssh://box?ssh-key=$T/key.id&remote-program=$T/there/nix-store&remote-store=$T/$2$3" --no-check-sigs $m 2>&1 | grep -v "^@\|^ \|^$" | tail -2 | plain; }
over --to d1 ""
over --to d1 "&base64-ssh-public-host-key=$(base64 -w0 < key.wrong.pub)"
over --to d1 "&base64-ssh-public-host-key=$(base64 -w0 < key.host.pub)"
echo "[127.0.0.1]:$port $(cut -d' ' -f1,2 key.host.pub)" > known
over --to d2 "&compress=true"
NFCXX_NIX_STORE=$T/d3 over --from d2 ""
at $T/d3 store verify --all --no-trust
