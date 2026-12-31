#!/usr/bin/env bash
# The translator's own loan check (scripts/mrustc-lean-loans.rb) against the borrow checker's cases: the MIR of every
# program of tests/mrustc-borrow/cases is translated as it is (--mir, no checker run on it). A program rustc and the
# checker reject (err_*) must never come out whole; the accepted ones listed below, the ones inside the translator's
# subset, must.
#
# Needs scripts/setup-mrustc.sh. Exit 77 (skip) without it.
cd "$(dirname "$0")/../.."
if [ ! -x build/mrustc/src/bin/mrustc ]; then
  echo "SKIP tests/mrustc-lean/loans: need mrustc (scripts/setup-mrustc.sh)"
  exit 77
fi
whole="ok_call_mut ok_copy_while_borrowed ok_field_borrows ok_loop_scope ok_move_after_last_use ok_nll_last_use ok_scoped_mut"
tmp=$(mktemp -d); trap 'rm -rf "$tmp"' EXIT
ls tests/mrustc-borrow/cases/*.rs | xargs -P "$(nproc)" -I{} sh -c \
  'MRUSTC_BORROWCK_KEEP="$2/$(basename "$1" .rs)" scripts/mrustc-borrowck.rb "$1" >/dev/null 2>&1' sh {} "$tmp"
fail=0; dumps=0; rejected=0
for d in "$tmp"/*/; do
  name=$(basename "$d")
  [ -f "$d/prog.mir" ] || continue
  dumps=$((dumps + 1))
  if ! scripts/mrustc-to-lean.rb --mir "$d/prog.mir" > "$d/out.lean" 2> "$d/log"; then
    echo "FAIL $name: the translator failed"; tail -3 "$d/log" | sed 's/^/  /'; fail=1; continue
  fi
  left=$(grep -c '^-- not translated' "$d/out.lean")
  case $name in
    err_*)
      rejected=$((rejected + 1))
      if [ "$left" = 0 ]; then echo "FAIL $name: a rejected program was translated whole"; fail=1; fi ;;
  esac
  case " $whole " in
    *" $name "*)
      if [ "$left" != 0 ]; then
        echo "FAIL $name: was translated whole before"; grep '^-- not translated' "$d/out.lean" | sed 's/^/  /'; fail=1
      fi ;;
  esac
done
for name in $whole; do
  [ -f "$tmp/$name/prog.mir" ] || { echo "FAIL $name: no dump"; fail=1; }
done
# Every line of the program's own functions in those dumps is a form the reader knows (docs/notes/mrustc-mir-format.md).
if ! ruby -e 'require "./scripts/mrustc-mir"
  bad = Dir["#{ARGV[0]}/*/prog.mir"].flat_map { |f| MrustcLean::Dump.new(File.read(f)).unknown }.uniq
  bad.first(10).each { |l| puts "  #{l[0, 120]}" }
  exit(bad.empty? ? 0 : 1)' "$tmp"; then
  echo "FAIL: statements the dump reader does not know"; fail=1
fi
[ "$rejected" -gt 200 ] || { echo "FAIL: only $rejected rejected programs were dumped"; fail=1; }
[ "$fail" = 0 ] && echo "PASS tests/mrustc-lean/loans: $dumps dumps, $rejected rejected programs, none translated whole"
exit "$fail"
