#!/bin/bash
# prog --serve against php -S: the program compiled from tests/phpfe/serve answers the same requests with the same
# responses (Date dropped, the two servers' ports made one). Run by tests/phpfe/run.sh as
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
    curl -g -s --noproxy '*' -i "$@" "http://127.0.0.1:$pt$p" |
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
if [ "$fail" -ne 0 ]; then exit 1; fi
echo "$n"
