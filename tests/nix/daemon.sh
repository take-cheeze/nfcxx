#!/usr/bin/env bash
# daemon.sh TOOL: "nix daemon", for tests/nix/run.sh: daemon.expected. This tool's client and a client written here (raw.rb) talk to it by
# its socket and by ssh-ng://, whose "ssh" is a script that runs the command here or (relay.rb) is a client of the socket. STOCK=1: stock Nix is a client too, in both ways. Run in
# a new, empty directory; needs Ruby. NIX_CONFIG has what builds need.
set -u
T=$PWD TOOL=$1
export HOME=$T/h NFCXX_NIX_STORE=$T/store; unset XDG_CONFIG_HOME XDG_CACHE_HOME NIX_REMOTE NIX_DAEMON_SOCKET_PATH; mkdir h bin there
ln -s "$TOOL" there/nix-daemon; ln -s "$TOOL" there/nix-store
export NIX_CONFIG="$NIX_CONFIG
extra-experimental-features = ca-derivations impure-derivations"
cat > bin/ssh <<E
#!/usr/bin/env bash
[ "\$1" != -O ] || exit 255   # stock Nix asks for a connection to share
case "\$*" in *"-oLocalCommand=echo started"*) echo started;; esac   # what it waits for
while [ \$# != 0 ] && [ "\$1" != -- ]; do shift; done; shift   # stock: HOST OPTIONS -- COMMAND; ours: OPTIONS -- HOST COMMAND
[ -n "\${STOCK_CLIENT:-}" ] || shift
case "\${THERE:-}" in *socket) exec ruby $T/relay.rb "\$THERE";; esac
export NFCXX_NIX_STORE=\${THERE:-$T/other} PATH=$T/there:\$PATH NIX_CONFIG="\${THERE_CONFIG:-\${NIX_CONFIG:-}}"; unset NIX_REMOTE
exec sh -c "\$*"
E
cat > relay.rb <<'E'
# relay.rb SOCKET: this tool's client with the daemon at SOCKET
require "socket"
Dir.chdir(File.dirname(ARGV[0]))   # it may have a long name
s = UNIXSocket.new(File.basename(ARGV[0]))
Thread.new do
  IO.copy_stream($stdin, s)
  s.close_write
end
IO.copy_stream(s, $stdout)
E
chmod +x bin/ssh; export PATH=$T/bin:$PATH
cat > b.nix <<'E'
{ x ? "" }: let sh = name: args: script: derivation ({ name = name + x; system = builtins.currentSystem; builder = "/bin/sh"; PATH = "/bin"; args = [ "-e" "-c" script ]; } // args);
  ca = { __contentAddressed = true; outputHashMode = "recursive"; outputHashAlgo = "sha256"; };
in rec { dep = sh "dep" { } "echo daemon > $out";
  multi = sh "multi" { outputs = [ "out" "dev" ]; inherit dep; } "echo hello log; echo $dep > $out; mkdir -p $dev; ln -s $out $dev/out; echo built";
  bad = sh "bad" { inherit dep; } "echo going wrong; exit 3"; after = sh "after" { inherit bad; } "";
  slow = sh "slow" { } "echo started; sleep 30; echo > $out";
  many = sh "many" { i = map (i: sh "m${toString i}" { inherit dep; } "sleep 0.3; echo > $out") [ 1 2 3 ]; } "echo > $out";
  one = sh "one" (ca // { outputs = [ "out" "lib" ]; inherit dep; }) "echo $dep $out > $out; echo $out > $lib"; user = sh "user" { inherit one; } "echo $one > $out";
  text = sh "text" (ca // { outputHashMode = "flat"; }) "echo text > $out"; flat = sh "flat" (ca // { outputHashMode = "flat"; outputHashAlgo = "sha1"; }) "echo flat > $out";
  imp = sh "imp" { __impure = true; } "cat /proc/sys/kernel/random/uuid > $out"; on = sh "on" { __impure = true; inherit imp; } "read x < $imp; echo $x > $out"; }
E
plain() { sed -E "s|$T|DIR|g; s|/nix/store/[0-9a-z]{32}-|STORE-|g; s/[0-9a-df-np-sv-z]{32}-/HASH-/g; s/t-1:[A-Za-z0-9+\/=]+/KEY/g; s/pid [0-9]+/pid N/g; s/user [a-z0-9_-]+( \(trusted\))?$/user U\1/; s/sha256:[0-9a-f]{64}/ID/g"; }
try() { echo "\$ $*" | plain; "$TOOL" "$@" 2>&1 | plain; }
at() { local s=$1; shift; NFCXX_NIX_STORE=$s try "$@"; }
ours() { "$TOOL" build --impure -f b.nix --no-link --print-out-paths "$@"; }
sorted() { LC_ALL=C sort; }
S=nix/var/nix/daemon-socket/socket
up() {   # STORE OPTIONS: the daemon of STORE is $daemon
  local s=$1; shift
  [ -d "$s" ] || mkdir "$s"
  : > "$s.log"
  NFCXX_NIX_STORE=$T/$s "$TOOL" daemon "$@" >> "$s.log" 2>&1 & daemon=$!
  until grep -q "^listening\|^error" "$s.log"; do sleep 0.02; done
}
down() { kill "${2:--TERM}" "$daemon"; wait "$daemon"; echo "$1: exit $?, $(ls "$T/$1/nix/var/nix/daemon-socket" | grep -c 'socket$') sockets"; }
until_gone() { for _ in $(seq 100); do "$@" || return 0; sleep 0.05; done; echo "still there: $*"; }
m=$(ours 'multi^*' 2>/dev/null | sed -n '/-dev$/p')
"$TOOL" key generate-secret --key-name t-1 > sec; "$TOOL" key convert-secret-to-public < sec > pub

echo "by a socket"
up d1; plain < d1.log; stat -c %a d1/$S
NFCXX_NIX_STORE=$T/d1 "$TOOL" daemon 2>&1 | plain
export THERE=$T/d1/$S   # what ssh-ng://there is
try copy --to ssh-ng://there "$m"; try copy --no-check-sigs --to ssh-ng://there "$m"
at "$T/c1" copy --from ssh-ng://there "$m"
at "$T/c1" copy --no-check-sigs --from ssh-ng://there "$m"
at "$T/c1" store verify --all --no-trust
at "$T/c1" copy --no-check-sigs --all --from ssh-ng://there
down d1; plain < d1.log | sort | uniq -c | sed 's/^ *//' | grep -v accepted
ruby -rsocket -e 'UNIXServer.new(ARGV[0])' d1/$S   # left behind
up d1; ls d1/$S; down d1 -INT
echo x > d1/$S; up d1; plain < d1.log; wait $daemon; rm d1/$S
long=$T/$(printf 'x%.0s' {1..120}); mkdir "$long"; export NIX_DAEMON_SOCKET_PATH=$long/socket
up d1; THERE=$long/socket at "$T/c1" copy --no-check-sigs --to ssh-ng://there "$m"; kill $daemon; wait $daemon; ls "$long"; unset NIX_DAEMON_SOCKET_PATH

echo "by ssh-ng"
export THERE=$T/s1
try copy --no-check-sigs --to ssh-ng://there "$m"
at "$T/s2" copy --from ssh-ng://there "$m"
at "$T/s2" copy --no-check-sigs --all --from ssh-ng://there
at "$T/s2" store verify --all --no-trust
at "$T/s2" copy --from ssh-ng://there /nix/store/0123456789abcdfghijklmnpqrsvwxyz-none
at "$T/s1" path-info --sigs "$m"
B="there $("$TOOL" eval --impure --raw --expr builtins.currentSystem) - 2 1 ca-derivations"
far() { "$TOOL" build --impure -f b.nix --no-link --max-jobs 0 --builders "${ng-ssh-ng://}$B" --print-out-paths "$@" 2>&1 | plain; }
far --argstr x r -L 'multi^*'
try log --impure -f b.nix --argstr x r multi
far --argstr x r bad
echo "content-addressed and impure"
export THERE=$T/s3
far 'one^*' user text flat imp on | grep -v "^these\|^  \|^copying" | sorted
far 'one^*' user text flat   # known now
NFCXX_NIX_STORE=$T/s3 "$TOOL" path-info --all | sed 's/^[^-]*-//' | grep -v "drv$" | sorted | xargs
at "$T/s3" store verify --all --no-trust
NFCXX_NIX_STORE=$T/local ours 'one^*' user text flat >local.out 2>/dev/null; ours 'one^*' user text flat 2>/dev/null | cmp - local.out && echo "the same as when built here"
THERE_CONFIG="$NIX_CONFIG
experimental-features =" NFCXX_NIX_STORE=$T/c3 far text | sed '$!d'
echo "by ssh://"
export THERE=$T/s4; ng='' NFCXX_NIX_STORE=$T/c2 far 'one^*' imp | grep -v "^these\|^  \|^copying" | sorted
echo "what outputs are"
for c in "" "require-sigs = false"; do   # taken from another machine, whose word needs a signature
  echo "[$c]"
  NFCXX_NIX_STORE=$T/w${#c} NIX_CONFIG="$NIX_CONFIG
substituters = ssh-ng://there
$c" THERE=$T/s3 THERE_CONFIG=$NIX_CONFIG ours user 2>&1 | plain | sorted
done
export THERE=$T/s5; try copy --no-check-sigs --to ssh-ng://there --impure -f b.nix one user
NFCXX_NIX_STORE=$T/s5 ours one user --max-jobs 0 2>&1 | plain

echo "not trusted"
up u1 --force-untrusted; export THERE=$T/u1/$S; U=ssh-ng://there
try copy --no-check-sigs --to "$U" "$m"
"$TOOL" store sign -k sec -r "$m" 2>/dev/null; try copy --to "$U" "$m"
kill $daemon; wait $daemon; NIX_CONFIG="$NIX_CONFIG
trusted-public-keys = $(cat pub)" up u1 --force-untrusted
try copy --to "$U" "$m"; try copy --to "$U" --impure -f b.nix one
cat > raw.rb <<'E'
# raw.rb SOCKET: requests that no client of Nix would send
require "socket"
require "timeout"
S = "/nix/store/"
class Raw
  def initialize(version = 0x122)
    @s = UNIXSocket.new(ARGV[0])
    put(0x6e697863); num; num; put(version, 0, 0)
    str
    answer
  end
  attr_reader :s
  def put(*l) = l.each { |x| x.is_a?(Array) ? put(x.size, *x) : @s.write(x.is_a?(Integer) ? [x].pack("Q<") : [x.bytesize].pack("Q<") + x.b + "\0" * (-x.bytesize % 8)) }
  def num = (@s.read(8) || raise(EOFError)).unpack1("Q<")
  def str
    n = num
    r = @s.read(n)
    @s.read(-n % 8)
    r
  end
  def fields = num.times { num == 1 ? str : num }
  def answer
    loop do
      case num
      when 0x616c7473 then return "ok"
      when 0x63787470
        str; num; str
        t = str
        num; num.times { num; str }
        return t.gsub(/[0-9a-z]{32}-/, "HASH-").inspect
      when 0x6f6c6d67 then puts "  message: #{str.inspect}"
      when 0x53545254 then num; num; num; str; fields; num
      when 0x53544f50 then num
      when 0x52534c54 then num; num; fields
      end
    end
  end
  def alive
    put(1, S + "0" * 32 + "-x")
    answer == "ok" ? "and goes on" : "and is out of step"
  end
end
def try(what, *l, more: nil)
  r = Raw.new
  a = Timeout.timeout(20) do
    begin
      r.put(*l)
      r.s.write(more) if more
    rescue Errno::EPIPE, Errno::ECONNRESET   # it says why before it closes
    end
    r.answer
  end
  after = begin
    r.alive
  rescue EOFError, SystemCallError
    "and closes"
  end
  puts "#{what}: #{a}, #{after}"
rescue EOFError, SystemCallError
  puts "#{what}: closes"
end
part = ->(t) { [t.bytesize].pack("Q<") + t.b }
x = S + "0123456789abcdfghijklmnpqrsvwxyz-x"
drv = 'Derive([("out","%s","","")],[],[],"x","/bin/sh",[],[("out","%s")])' % [x, x]
begin
  Raw.new(0x118)
rescue EOFError, SystemCallError
  puts "an old client: closes"
end
try "unknown request", 99
try "obsolete request", 5, x
try "no store path", 1, "/etc/passwd"
try "a path that leads out", 1, S + "../../etc/passwd"
try "a long string", 1, 1 << 60
try "a name that leads out", 7, "../x", "fixed:r:sha256", [], 0, more: part.("x") + part.("")
try "an unknown kind", 7, "x", "\e[31mx", [], 0, more: part.("x") + part.("")
try "no archive", 7, "x", "fixed:r:sha256", [], 0, more: part.("x" * 30) + part.("")
try "an archive that ends early", 7, "x", "fixed:r:sha256", [], 0, more: part.([13].pack("Q<") + "nix-archive-1\0\0\0") + part.("")
try "a reference that is not there", 7, "x", "text:sha256", [x], 0, more: part.("x") + part.("")
try "a derivation with a false path", 7, "x.drv", "text:sha256", [], 0, more: part.(drv) + part.("")
try "a derivation that is none", 7, "x.drv", "text:sha256", [], 0, more: part.("x") + part.("")
info = [x, "", "0" * 64, [], 0, 120, 1, [], ""]
try "no signature", 39, *info, 0, 1, more: part.("x" * 999) + part.("")
bytes = info.map { |i| i.is_a?(Integer) ? [i].pack("Q<") : i.is_a?(Array) ? [0].pack("Q<") : [i.bytesize].pack("Q<") + i + "\0" * (-i.bytesize % 8) }.join
try "no signature, of many", 44, 0, 1, more: part.([1].pack("Q<") + bytes) + part.("")
try "a derivation as it is", 36, x + ".drv", 1, "out", x, "", "", [], "x", "/bin/sh", [], 0, 0
try "a repair", 9, [x], 1
try "repairs", 35, 1, 1
try "a root", 47, x, "/tmp/x"
try "a relative root", 12, "x/../y"
try "no liveness", 20, 3, [x], 1, 0, 0, 0, 0
try "a log", 45, x[11..] + ".drv", more: part.("x") + part.("")
try "settings", 19, 0, 0, 0, 3, 1, 0, 0, 0, 0, 0, 0, 1, 3, "require-sigs", "false", "substituters", "https://example.org", "timeout", "0"
try "a realisation", 42, %({"id":"sha256:#{"0" * 64}!out","outPath":"0123456789abcdfghijklmnpqrsvwxyz-x"})
E
ruby raw.rb "$T/u1/$S"
at "$T/u1" store verify --all --no-trust
down u1; grep -a "^error" u1.log | sort | uniq -c | sed 's/^ *//'
echo "who is trusted"
me=$(id -un) mine=$(id -gn)
for u in "" "$me" "@$mine" "*" "none @none"; do
  NIX_CONFIG="${u:+trusted-users = $u}" up u2
  ruby -rsocket -e 'UNIXSocket.new(ARGV[0]).write("x")' u2/$S; until grep -q accepted u2.log; do sleep 0.02; done
  [ "$u" = "$me" ] && u=me; [ "$u" = "@$mine" ] && u=@mine
  echo "[$u]$(sed -n 's/.*user [^ ]*//p' u2.log)"; kill $daemon; wait $daemon
done

echo "several clients"
up p1; export THERE=$T/p1/$S U=ssh-ng://there; js=()
for i in 1 2 3 4 5 6; do "$TOOL" copy --no-check-sigs --to "$U" "$m" >p.$i 2>&1 & js+=($!); done; for i in 1 2 3 4 5 6; do wait "${js[i-1]}" || cat p.$i; done
at "$T/p1" store verify --all --no-trust
at "$T/p1" store gc
cat > kill.rb <<'E'
# kill.rb SOCKET DRV!OUT [stay]: a client that starts a build and goes away when it runs, or stays for as long as the daemon does
require "socket"
s = UNIXSocket.new(ARGV[0])
put = ->(*l) { l.each { |x| s.write(x.is_a?(Integer) ? [x].pack("Q<") : [x.bytesize].pack("Q<") + x + "\0" * (-x.bytesize % 8)) } }
put.(0x6e697863, 0x122, 0, 0, 9, 1, ARGV[1], 0)
b = "".b
b << s.readpartial(4096) until b.include?("started")
begin
  File.write("runs", "")
  s.read
rescue SystemCallError   # it was killed
end if ARGV[2]
E
slow=$(NFCXX_NIX_STORE=$T/p1 "$TOOL" eval --raw --impure -f b.nix --argstr x "$$" slow.drvPath)
folders() { ls p1/nix/var/nix/builds p1/nix/var/nix/temproots | grep -v ":$" | grep -q .; }   # of builds, and what clients keep
for i in 1 2; do ruby kill.rb p1/$S "$slow!out"; until_gone folders; done
NFCXX_NIX_STORE=$T/p1 timeout 5 "$TOOL" store gc | sed 's/, .*//'   # nothing holds a lock
# the end of the daemon is the end of its builds
slow=$(NFCXX_NIX_STORE=$T/p1 "$TOOL" eval --raw --impure -f b.nix --argstr x "$$" slow.drvPath)
for s in -TERM -KILL; do
  rm -f runs; ruby kill.rb p1/$S "$slow!out" stay & c=$!; until [ -e runs ]; do sleep 0.02; done
  if [ $s = -TERM ]; then down p1; else kill -9 $daemon; wait $daemon 2>/dev/null; fi
  wait $c; until_gone folders; up p1
done
down p1

if [ -n "${STOCK:-}" ]; then
  echo "stock Nix"
  export STOCK_CLIENT=1; up x1; H=(--extra-experimental-features "nix-command flakes ca-derivations impure-derivations")
  export THERE=$T/x2 THERE_CONFIG=$NIX_CONFIG NIX_CONFIG="substituters ="
  for to in "unix://$T/x1/$S?root=$T/x1" "ssh-ng://there"; do
    echo "$to" | plain
    X() { echo "\$ $*" | plain; nix "${H[@]}" "$@" --store "$to" 2>&1 | plain | sed 's/^     *//; /^checking /d'; }
    N() { echo "\$ $*" | plain; "$@" --store "$to" 2>&1 | plain; }
    X store info
    X build --impure -f b.nix -L --no-link --print-out-paths 'multi^*'
    X build --impure -f b.nix --no-link --keep-going bad after | sorted
    X build --impure -f b.nix --no-link --print-out-paths 'one^*' user text flat imp on | sorted
    X build --impure -f b.nix --no-link --rebuild dep
    X build --impure -f b.nix --no-link --dry-run many | sorted
    X build --impure -f b.nix --no-link --max-jobs 3 many | sorted
    X store add h; X store add --mode flat b.nix; X store add --mode text b.nix; X store add --hash-algo sha512 h
    X store sign -k sec "$m"; X path-info --sigs "$m"
    X store path-from-hash-part "${m:11:32}"
    for q in --referrers --deriver --valid-derivers --references; do N nix-store -q $q "$m"; done
    N nix-store -q --outputs "$("$TOOL" eval --raw --impure -f b.nix multi.drvPath)"
    X realisation info --impure -f b.nix one
    X store verify --all --no-trust; X store optimise; N nix-store --verify --check-contents
    nix "${H[@]}" copy --from "$to" --to "file://$T/cache${#to}" "$m" >/dev/null 2>&1; nix "${H[@]}" copy --from "file://$T/cache${#to}" --to "$T/back${#to}" --no-check-sigs "$m" >/dev/null 2>&1 && echo "copied"
    nix "${H[@]}" build --impure -f b.nix --argstr x root dep -o "$T/h/r" --store "$to" 2>&1 | plain
    if [ "$to" != ssh-ng://there ]; then N nix-store --gc --print-roots; X store delete "$(readlink h/r)" | head -1; rm h/r; fi
    N nix-store --gc --print-live; X store delete "$m"
    X store gc | sed 's/, .*//'
    X path-info --all
    nix "${H[@]}" copy --no-check-sigs --from "local?root=$T/store" --to "$to" "$m" 2>&1 | plain | sorted
  done
  js=(); for i in 1 2 3 4; do nix "${H[@]}" build --impure -f b.nix --no-link --print-out-paths many --store "unix://$T/x1/$S" > q.$i 2>/dev/null & js+=($!); done; wait "${js[@]}"
  cat q.? | plain | sort | uniq -c | sed 's/^ *//'
  down x1
  NIX_CONFIG=$THERE_CONFIG up x3 --force-untrusted; echo "not trusted"
  nix "${H[@]}" store info --store "unix://$T/x3/$S" 2>&1 | grep Trusted
  nix "${H[@]}" copy --no-check-sigs --from "local?root=$T/store" --to "unix://$T/x3/$S" "$m" 2>&1 | plain | grep -v "^copying\|'store'" | sed 's/^ *//'
  nix "${H[@]}" build --option require-sigs false --impure -f b.nix --no-link --print-out-paths multi --store "unix://$T/x3/$S?root=$T/x3" 2>&1 | plain | grep -v "'store'"
  down x3
  if [ "$(id -u)" = 0 ] && unshare -m true 2>/dev/null; then   # stock does not build in a store below /tmp, so its store is elsewhere for a moment
    echo "as a builder of stock Nix"; export THERE=$T/x5
    NIX_CONFIG="$NIX_CONFIG
extra-experimental-features = ca-derivations" unshare -m bash -c 'mount --bind "$0" /mnt && "$@"' "$T" nix "${H[@]}" build --impure -f b.nix 'multi^*' 'one^*' user --store "local?root=/mnt/x4" --no-link --max-jobs 0 \
      --builders "ssh-ng://$B" --print-out-paths 2>&1 | plain | grep -v "^copying\|^these\|^  " | sorted
  fi
  echo "end of stock"
fi
