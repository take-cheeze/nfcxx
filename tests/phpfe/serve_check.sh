#!/bin/bash
# prog --serve against php -S: the program compiled from tests/phpfe/serve answers the same requests with the same
# responses (Date dropped, the two servers' ports made one), each request with Connection: close, as php -S answers
# every request; then requests php -S has no answer for: kept connections (keep-alive, pipelining) and concurrent
# ones. Run by tests/phpfe/run.sh as
#   serve_check.sh PROG WORKDIR php [php options...]
# Prints the number of requests compared; exits 1 on a difference.
prog=$1
work=$2
shift 2
sd="$(cd "$(dirname "$0")" && pwd)/serve"
port=$((20000 + $$ % 20000))
pport=$((port + 1))
mkdir -p "$work/sess_ref" "$work/sess_got"
"$@" -d session.save_path="$work/sess_ref" -S "127.0.0.1:$pport" -t "$sd" > "$work/serve_ref.log" 2>&1 &
rpid=$!
TMPDIR="$work/sess_got" "$prog" --serve "127.0.0.1:$port" -t "$sd" > "$work/serve_got.log" 2>&1 &
spid=$!
trap 'kill $rpid $spid 2> /dev/null' EXIT
up() { curl -s --noproxy '*' -o /dev/null "http://127.0.0.1:$1/style.css"; }
for _ in $(seq 100); do
  up "$port" && up "$pport" && break
  sleep 0.1
done

fail=0
n=0
req() {
  local p=$1
  shift
  for pt in "$pport" "$port"; do
    curl -g -s --noproxy '*' -i -H 'Connection: close' "$@" "http://127.0.0.1:$pt$p" |
      sed -e '/^Date:/d' -e "s/127\.0\.0\.1:$pt/HOST/g" -e "s/\"$pt\"/\"PORT\"/g" \
        -e 's/=[0-9a-f]\{32\}; path=/=SID; path=/' > "$work/serve.$pt"
  done
  n=$((n + 1))
  if ! cmp -s "$work/serve.$pport" "$work/serve.$port"; then
    echo "FAIL serve $p $*"
    diff -a "$work/serve.$pport" "$work/serve.$port" | head -10
    fail=1
  fi
}

ck='Cookie: q=1; r=a+b%20c; s[x]=1; q=2'
req /
req '/?a=1&b[]=2&b[]=3&c[k]=v&d' -H "$ck"
req '/some/path?x=1' -d 'p=1&arr[]=2&n.dot=3' -H "$ck"
req /index.php/x/y -X PUT -H 'Content-Type: application/json' -d '{"a":1}'
req / -I
req '/missing/route'
req /sub
req /sub/
req /sub/q/r
req /sub/q.x
req /sub/notes.txt
req /style.css
req /missing.css
req /style.css -I
for c in '' redirect created status code type json exit late throw clear; do req "/headers.php?case=$c"; done
# sessions: a cookie of the test's own id (each server keeps its sessions in its own directory), a new id (its
# cookie's value hidden), regenerated, written early, destroyed, another session name
sid="t$$x$(date +%s)"
for q in 'tag=a' 'tag=b' 'tag=c&close=1' 'tag=d' 'regen=1' 'tag=e&destroy=1' 'tag=f'; do
  req "/session.php?$q" -H "Cookie: PHPSESSID=$sid"
done
req '/session.php?tag=new'
req '/session.php?name=OTHER&tag=o' -H "Cookie: OTHER=$sid; PHPSESSID=nothing"
req '/session.php?tag=bad' -H 'Cookie: PHPSESSID=bad!id'
req /api/upload.php -F 'name=value' -F 'list[]=1' -F "doc=@$sd/style.css;type=text/css" -F 'empty=@/dev/null'

# One connection: the bodies are php -S's, and curl's log says it was kept.
u=(/ /style.css '/headers.php?case=json' /sub/notes.txt '/?k=1')
for pt in "$pport" "$port"; do
  args=()
  for p in "${u[@]}"; do args+=("http://127.0.0.1:$pt$p" -o "$work/keep.$pt.$((${#args[@]} / 3))"); done
  curl -g -s -v --noproxy '*' "${args[@]}" 2> "$work/keep.$pt.log"
done
for i in "${!u[@]}"; do
  n=$((n + 1))
  sed -i -e "s/127\.0\.0\.1:$pport/HOST/g" -e "s/\"$pport\"/\"PORT\"/g" "$work/keep.$pport.$i"
  sed -i -e "s/127\.0\.0\.1:$port/HOST/g" -e "s/\"$port\"/\"PORT\"/g" "$work/keep.$port.$i"
  if ! cmp -s "$work/keep.$pport.$i" "$work/keep.$port.$i"; then
    echo "FAIL serve keep-alive ${u[$i]}"
    diff -a "$work/keep.$pport.$i" "$work/keep.$port.$i" | head -10
    fail=1
  fi
done
n=$((n + 1))
if [ "$(grep -c 'Re-using existing connection' "$work/keep.$port.log")" -ne $((${#u[@]} - 1)) ]; then
  echo "FAIL serve keep-alive: the connection was not kept"
  grep -E '^[*<] ' "$work/keep.$port.log" | head -20
  fail=1
fi

# Pipelined: three requests in one write are answered in order, the last one closing the connection.
n=$((n + 1))
exec 3<> "/dev/tcp/127.0.0.1/$port"
printf 'GET /style.css HTTP/1.1\r\nHost: h\r\n\r\nGET /headers.php?case=json HTTP/1.1\r\nHost: h\r\n\r\nHEAD /sub/notes.txt HTTP/1.1\r\nHost: h\r\nConnection: close\r\n\r\n' >&3
timeout 10 cat <&3 > "$work/pipe.out"
exec 3<&-
got=$(grep -a -o -E 'HTTP/1\.1 [0-9]{3}|Connection: [a-z-]+|Content-Length: [0-9]+' "$work/pipe.out" | tr '\n' ' ')
want="HTTP/1.1 200 Connection: keep-alive Content-Length: $(wc -c < "$sd/style.css") "
want+="HTTP/1.1 200 Connection: keep-alive Content-Length: $(curl -s --noproxy '*' "http://127.0.0.1:$pport/headers.php?case=json" | wc -c) "
want+="HTTP/1.1 200 Connection: close Content-Length: $(wc -c < "$sd/sub/notes.txt") "
if [ "$got" != "$want" ]; then
  echo "FAIL serve pipelined"
  echo "  want: $want"
  echo "  got:  $got"
  fail=1
fi

# Concurrent: 16 clients at once, each answered as php -S answers it alone.
n=$((n + 1))
curl -s --noproxy '*' "http://127.0.0.1:$pport/?c=1" | sed "s/$pport/PORT/g" > "$work/conc.want"
cs=()
for i in $(seq 16); do
  curl -s --noproxy '*' "http://127.0.0.1:$port/?c=1" | sed "s/$port/PORT/g" > "$work/conc.$i" &
  cs+=($!)
done
wait "${cs[@]}"
for i in $(seq 16); do
  if ! cmp -s "$work/conc.want" "$work/conc.$i"; then
    echo "FAIL serve concurrent $i"
    diff -a "$work/conc.want" "$work/conc.$i" | head -10
    fail=1
    break
  fi
done

if [ "$fail" -ne 0 ]; then exit 1; fi
echo "$n"
