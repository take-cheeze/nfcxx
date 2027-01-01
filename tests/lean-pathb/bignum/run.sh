#!/usr/bin/env bash
# The runtime's Int and Nat beyond 64 bits against Ruby's integers: every operation on numbers around the word sizes and
# on random ones of up to 900 digits. Built without GMP (the runtime's own integers), with the address and
# undefined-behaviour checks where the compiler has them, and with GMP where gmp.h is there.
#
# Exit 77 (skip) when ruby is not available.
set -u
here="$(cd "$(dirname "$0")" && pwd)"
command -v ruby >/dev/null 2>&1 || { echo "SKIP tests/lean-pathb/bignum: need ruby"; exit 77; }
work=$(mktemp -d "${TMPDIR:-/tmp}/lean-pathb-bignum-XXXXXX")
trap 'rm -rf "$work"' EXIT
fail=0
ruby - "$work/in" "$work/want" <<'RUBY'
rng = Random.new(20261225)
edges = [0, 1, 2, 3, 7, 10, 10**9, 10**18]
[31, 32, 33, 62, 63, 64, 65, 95, 96, 127, 128, 129, 512, 513].each { |k| edges.push(2**k - 1, 2**k, 2**k + 1) }
some = lambda do
  v = case rng.rand(5)
      when 0 then edges.sample(random: rng)
      when 1 then rng.rand(2**rng.rand(1..64))
      when 2 then rng.rand(2**rng.rand(1..200))
      # runs of ones and zeros: the rare steps of a long division
      when 3 then (0...rng.rand(1..8)).reduce(0) { |a, _| (a << 32) + [0, 1, 2**31, 2**32 - 1, 2**32 - 2, rng.rand(2**32)].sample(random: rng) }
      else rng.rand(2**rng.rand(1..3000))
      end
end
near = ->(x) { x + rng.rand(-2..2) }
euclid = lambda do |a, b| # the remainder is not negative; x / 0 = 0, x % 0 = x
  next [0, a] if b == 0
  m = a % b.abs
  [(a - m) / b, m]
end
int = {
  "add" => ->(a, b) { a + b }, "sub" => ->(a, b) { a - b }, "mul" => ->(a, b) { a * b },
  "div" => ->(a, b) { euclid.(a, b)[0] }, "mod" => ->(a, b) { euclid.(a, b)[1] },
  "lt" => ->(a, b) { a < b ? 1 : 0 }, "le" => ->(a, b) { a <= b ? 1 : 0 }, "eq" => ->(a, b) { a == b ? 1 : 0 },
  "abs" => ->(a, _) { a.abs }, "tonat" => ->(a, _) { [a, 0].max }, "neg" => ->(a, _) { -a }
}
nat = {
  "nadd" => ->(a, b) { a + b }, "nsub" => ->(a, b) { [a - b, 0].max }, "nmul" => ->(a, b) { a * b },
  "ndiv" => ->(a, b) { a / b }, "nmod" => ->(a, b) { a % b }, "neq" => ->(a, b) { a == b ? 1 : 0 },
  "nlt" => ->(a, b) { a < b ? 1 : 0 }, "and" => ->(a, b) { a & b }, "or" => ->(a, b) { a | b },
  "xor" => ->(a, b) { a ^ b }, "gcd" => ->(a, b) { a.gcd(b) }
}
File.open(ARGV[0], "w") do |input|
  File.open(ARGV[1], "w") do |want|
    ask = lambda do |op, a, b, r|
      input.puts "#{op} #{a} #{b}"
      f = r.to_f
      want.puts "#{r} #{f.infinite? ? (f > 0 ? "inf" : "-inf") : format("%.17g", f)}"
    end
    600.times do
      a = some.call
      b = rng.rand(4) == 0 ? [near.(a), 0].max : some.call
      a *= [b, 1].max if rng.rand(6) == 0
      nat.each { |op, f| ask.(op, a, b, f.(a, b)) unless b == 0 && op =~ /div|mod/ }
      s, e = rng.rand(300), rng.rand(40)
      ask.("shl", a, s, a << s)
      ask.("shr", a, s, a >> s)
      c = a % 2**rng.rand(1..90)
      ask.("npow", c, e, c**e)
      a = -a if rng.rand(2) == 0
      b = -b if rng.rand(2) == 0
      c = -c if rng.rand(2) == 0
      ask.("pow", c, e, c**e)
      int.each { |op, f| ask.(op, a, b, f.(a, b)) }
    end
  end
end
RUBY
check() { # name, flags...
  local name=$1; shift
  if ! cc -std=gnu11 -O1 -pthread -o "$work/$name" "$here/host.c" "$@" -lm -ldl 2> "$work/log"; then return 1; fi
  if ! "$work/$name" < "$work/in" > "$work/got" 2> "$work/err" || ! cmp -s "$work/got" "$work/want" || [ -s "$work/err" ]; then
    head -n 5 "$work/err"
    paste -d '\n' "$work/in" "$work/want" "$work/got" | awk 'NR%3==1{i=$0} NR%3==2{w=$0} NR%3==0&&$0!=w{print substr(i,1,300); print "  want " substr(w,1,200); print "  got  " substr($0,1,200); exit}'
    echo "FAIL: $name"; fail=1
    return 0
  fi
  echo "ok: $name, $(wc -l < "$work/in") operations"
}
check own || { cat "$work/log"; echo "FAIL: own does not build"; fail=1; }
check own-checked -g -fsanitize=address,undefined -fno-sanitize-recover=undefined || echo "skip: no sanitizers"
if echo '#include <gmp.h>' | cc -E - >/dev/null 2>&1; then
  check gmp -DLEANRT_HAVE_GMP -lgmp || { cat "$work/log"; echo "FAIL: gmp does not build"; fail=1; }
fi
[ "$fail" = 0 ] && echo "PASS tests/lean-pathb/bignum"
exit "$fail"
