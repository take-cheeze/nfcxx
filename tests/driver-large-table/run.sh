#!/usr/bin/env bash
# A table of 60,000 strings compiles in time that grows with its size (the names of the strings were searched for from the first one each time:
# minutes for the tables of double-conversion's tests), and a constexpr member that is defined again with another type is still an error.
cd "$(dirname "$0")/../.." || exit 1
export NFCXX_BACKEND=pathb NFCXX_PATHB_FALLBACK=none   # (the gcc backend has a front end of its own, without these fixes)
tmp=$(mktemp -d); trap 'rm -rf "$tmp"' EXIT
fail=0
ruby -e 'n = 60_000
  puts "struct S { double v; const char *s; int e; };", "extern const S table[] = {"
  n.times { |i| puts "{#{i}.5, \"#{i * 7}\", #{-i}}," }
  puts "};", "#include <cstdlib>", "int main() { long long n = 0; for (const S &s : table) n += std::atoi(s.s) + (long long)s.v + s.e;"
  puts "  return n != #{(0...n).sum { |i| i * 7 }}LL; }"' > "$tmp/t.cpp"
if timeout 90 ./nfcxx "$tmp/t.cpp" -o "$tmp/t" > "$tmp/log" 2>&1 && "$tmp/t"; then echo "ok   a table of 60,000 strings"
else echo "FAIL a table of 60,000 strings (in 90 s)"; tail -5 "$tmp/log"; fail=1; fi
again() {   # WANT TYPE
  sed "s/constexpr decltype(Table<F>::cache) Table/constexpr $2 Table/" tests/driver-large-table/again.cpp > "$tmp/a.cpp"
  local got=ok; ./nfcxx -std=c++11 "$tmp/a.cpp" -o "$tmp/a" > "$tmp/log" 2>&1 || got=error
  if [ $got = "$1" ]; then echo "ok   defined again as $2: $got"; else echo "FAIL defined again as $2: $got"; tail -5 "$tmp/log"; fail=1; fi
}
again ok "decltype(Table<F>::cache)"
again ok "array<int, 3>"
again error "array<int, 4>"
again error "array<long, 3>"
again error "int"
exit $fail
