#!/usr/bin/env bash
# nfcxx -freflection (docs/notes/reflection.md): the option reaches EDG (--set_flag=reflection) on every route of the driver,
# -fno-reflection takes it back, and __cpp_impl_reflection follows it. The reflection programs themselves are
# tests/cases/reflection_*.cpp (tests/run.sh) and tests/angelscript/run.sh.
#   NFCXX_BACKEND=pathb|gcc   (default: pathb and gcc)
cd "$(dirname "$0")/../.."
backends=${NFCXX_BACKEND:-"pathb gcc"}
unset NFCXX_BACKEND NFCXX
tmp=$(mktemp -d); trap 'rm -rf "$tmp"' EXIT
pass=0; fail=0
ok() { echo "ok   $1"; pass=$((pass + 1)); }
bad() { echo "FAIL $1: $2"; fail=$((fail + 1)); }

cat > "$tmp/refl.cpp" <<'EOF'
#include <meta>
struct P { int x; int y; };
int main() {
#ifndef __cpp_impl_reflection
  return 100;
#else
  constexpr int n = std::meta::nonstatic_data_members_of(^^P, std::meta::access_context::unchecked()).size();
  return __cpp_impl_reflection >= 202506L ? n + 40 : 101;
#endif
}
EOF
cat > "$tmp/macro.cpp" <<'EOF'
int main() {
#ifdef __cpp_impl_reflection
  return 1;
#else
  return 0;
#endif
}
EOF

# run NAME WANT ARGS...: nfcxx ARGS -o exe, then exe exits WANT
run() {
  local n=$1 want=$2; shift 2
  if ! out=$(./nfcxx "$@" -o "$tmp/exe" 2>&1); then bad "$n" "compile: $(grep -m1 -A1 ' error' <<<"$out" | tr '\n' ' ')"; return; fi
  "$tmp/exe"; local got=$?
  [ "$got" = "$want" ] && ok "$n" || bad "$n" "exit $got, want $want"
}

for be in default $backends; do
  sel=(); [ "$be" = default ] || sel=(--backend="$be")
  run "$be: -freflection" 42 "${sel[@]}" -std=c++26 -freflection "$tmp/refl.cpp"
  run "$be: -freflection twice" 42 "${sel[@]}" -std=c++26 -freflection -freflection "$tmp/refl.cpp"
  if ./nfcxx "${sel[@]}" -std=c++26 "$tmp/refl.cpp" -o "$tmp/exe" >"$tmp/err" 2>&1; then
    bad "$be: no -freflection, ^^ refused" "compiled"
  else ok "$be: no -freflection, ^^ refused"; fi
  if ./nfcxx "${sel[@]}" -std=c++26 -freflection -fno-reflection "$tmp/refl.cpp" -o "$tmp/exe" >"$tmp/err" 2>&1; then
    bad "$be: -fno-reflection after -freflection" "compiled"
  else ok "$be: -fno-reflection after -freflection"; fi
  run "$be: __cpp_impl_reflection with -freflection" 1 "${sel[@]}" -std=c++26 -freflection "$tmp/macro.cpp"
  run "$be: no __cpp_impl_reflection without it" 0 "${sel[@]}" -std=c++26 "$tmp/macro.cpp"
  # -c, then the link of the object
  if ./nfcxx "${sel[@]}" -std=c++26 -freflection -c "$tmp/refl.cpp" -o "$tmp/refl.o" 2>"$tmp/err"; then
    run "$be: -c then link" 42 "${sel[@]}" "$tmp/refl.o"
  else bad "$be: -c then link" "$(head -2 "$tmp/err" | tr '\n' ' ')"; fi
  if ./nfcxx "${sel[@]}" -std=c++26 -freflection -fsyntax-only "$tmp/refl.cpp" 2>"$tmp/err"; then ok "$be: -fsyntax-only"
  else bad "$be: -fsyntax-only" "$(head -2 "$tmp/err" | tr '\n' ' ')"; fi
done

echo "$pass passed, $fail failed"
[ "$fail" -eq 0 ]
