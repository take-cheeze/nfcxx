#!/usr/bin/env bash
# A constexpr member of a local class of a function template that cannot be constant for some arguments is an ordinary function there. In a
# function that is no template it is an error, before C++23.
cd "$(dirname "$0")" || exit 1
root=$PWD/../.. fail=0
tmp=$(mktemp -d); trap 'rm -rf "$tmp"' EXIT
export NFCXX_BACKEND=pathb NFCXX_PATHB_FALLBACK=none
for s in c++14 c++17 c++20 c++23; do
  if got=$("$root/nfcxx" -std=$s -O1 local.cpp -o "$tmp/t" 2> "$tmp/log" && "$tmp/t") && [ "$got" = "7 9 5" ]; then echo "ok   $s"
  else echo "FAIL $s: $got"; tail -5 "$tmp/log"; fail=1; fi
done
if "$root/nfcxx" -std=c++17 -DERROR -c local.cpp -o "$tmp/o" > "$tmp/log" 2>&1; then echo "FAIL a function that is no template: no error"; fail=1
elif tr -d ' \n' < "$tmp/log" | grep -q 'error:aconstexprfunctioncannothaveaparameterofnonliteral'; then echo "ok   a function that is no template: an error"
else echo "FAIL a function that is no template: another error"; tail -5 "$tmp/log"; fail=1; fi
# A table whose constant evaluation is given up part way, and that is then initialized at run time: the front end crashed.
if "$root/nfcxx" -std=c++20 table.cpp -o "$tmp/t" 2> "$tmp/log" && "$tmp/t"; then echo "ok   a long table of std::string members"
else echo "FAIL a long table of std::string members"; tail -5 "$tmp/log"; fail=1; fi
exit $fail
