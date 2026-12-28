#!/usr/bin/env bash
# The fork server (be/nfcxx_fork_server.h): each program compiled by a forked child gives the output, diagnostics and
# status of a plain compile with the same --preinclude. PATHB_CPFE, PATHB_BASE, EDG_BUILD: as scripts/pathb-dump.rb.
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../.." && pwd)
export cpfe=${PATHB_CPFE:-$root/build/pathb/cmake/bin/cpfe}
export base=${PATHB_BASE:-$root/build/pathb/edg-base}
[ -x "$cpfe" ] || { echo "SKIP: no cpfe (scripts/setup-pathb.sh)"; exit 0; }
grep -qa NFCXX_FORK_SERVER "$cpfe" || { echo "FAIL: $cpfe has no fork server: rerun scripts/setup-pathb.sh"; exit 1; }
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
cp -r "$here"/prefix.hpp "$here"/*.cpp "$here"/sub "$work"/
: > "$work/stand-in.cpp"

# the command line pathb-dump.rb gives cpfe (NUL-separated), and the environment it sets
cat > "$work/log.sh" <<'SH'
#!/bin/sh
printf '%s\0' "$@" > "$0.argv"
env -0 | grep -z '^NFCXX_PATHB' > "$0.env"
SH
chmod +x "$work/log.sh"
echo 'int main() {}' > "$work/probe.cc"
PATHB_CPFE="$work/log.sh" PATHB_BASE=$base ruby "$root/scripts/pathb-dump.rb" --ir "$work/probe.cc"
mapfile -d '' args < "$work/log.sh.argv"
unset 'args[-1]'   # the source
for i in "${!args[@]}"; do
  case ${args[$i]} in --template_info_file=*) args[$i]=--template_info_file=$work/used.ti ;; esac
done
mapfile -d '' vars < "$work/log.sh.env"

# sub/local: another directory than the stand-in's, with a BOM and an include from beside it
programs=(basic templates exceptions statics error main_only sub/local)
plain() { (cd "$base" && env "${vars[@]}" "$cpfe" "${args[@]}" --preinclude "$work/prefix.hpp" "$1"); }
# again with (loc "FILE" LINE) statements, which have the file names and lines in the output
dotest() {
for p in "${programs[@]}"; do
  s=0; plain "$work/$p.cpp" > "$work/$p.plain" 2> "$work/$p.plain.err" || s=$?
  echo "$s" > "$work/$p.plain.status"
done

# one server for all of them, the programs twice over (a child must leave nothing behind for the next)
coproc SERVER { cd "$base" && env "${vars[@]}" NFCXX_FORK_SERVER=1 "$cpfe" "${args[@]}" --preinclude "$work/prefix.hpp" "$work/stand-in.cpp"; }
read -r line <&"${SERVER[0]}"; [ "$line" = ready ] || { echo "FAIL: no server ($line)"; exit 1; }
for round in 1 2; do
  for p in "${programs[@]}"; do
    printf '%s\0%s\0%s\0\0' "$work/$p.cpp" "$work/$p.fork" "$work/$p.fork.err" >&"${SERVER[1]}"
    read -r word s <&"${SERVER[0]}"
    [ "$word" = done ] || { echo "FAIL: $p: the server said $word"; exit 1; }
    [ "$s" = "$(cat "$work/$p.plain.status")" ] || { echo "FAIL: $p: status $s"; cat "$work/$p.fork.err"; exit 1; }
    cmp "$work/$p.plain" "$work/$p.fork" || { echo "FAIL: $p: output differs (round $round)"; exit 1; }
    cmp "$work/$p.plain.err" "$work/$p.fork.err" || { echo "FAIL: $p: diagnostics differ"; diff "$work/$p.plain.err" "$work/$p.fork.err"; exit 1; }
  done
done
# a source that is not there fails that request only
printf '%s\0%s\0%s\0\0' "$work/absent.cpp" "$work/x" "$work/x.err" >&"${SERVER[1]}"
read -r word s <&"${SERVER[0]}"
[ "$word $s" = "done 2" ] || { echo "FAIL: absent source: $word $s"; exit 1; }
exec {SERVER[1]}>&-
wait "$SERVER_PID"
}
dotest
vars+=(NFCXX_IR_LOC=1)
dotest
grep -q '(loc ".*sub/local.cpp"' "$work/sub/local.fork" || { echo "FAIL: no loc"; exit 1; }
vars+=(NFCXX_PATHB_MODE=il)   # the IL dump instead of the IR
dotest
[ "$(cat "$work/error.plain.status")" != 0 ] || { echo "FAIL: error.cpp compiled"; exit 1; }
[ -s "$work/basic.plain" ] || { echo "FAIL: no output"; exit 1; }
echo "PASS: ${#programs[@]} programs, as IR, IR with loc and IL dump, fork server output equals plain"
