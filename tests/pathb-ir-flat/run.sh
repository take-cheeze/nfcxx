#!/usr/bin/env bash
# scripts/pathb-ir-flat.rb (the IR as flat arrays) against scripts/pathb-ir-opt.rb: --prune-unused writes the same bytes for each IR
# file of the test suites, for the forms below and for the arguments' files. PATHB_IR_FLAT_BIN names a compiled helper to run
# instead of the script.
#
#   tests/pathb-ir-flat/run.sh [FILE.ir ...]
set -u
cd "$(dirname "$0")/../.." || exit 1
work=$(mktemp -d "${TMPDIR:-/tmp}/pathb-ir-flat.XXXXXX")
trap 'rm -rf "$work"' EXIT
# names of every quoted form, an escape in a string, an empty form, forms with no head, a vtable with and without its class's
# function, each kind of root, an alias, an x87 thunk, an atom of 7 and of 8 bytes, and two forms of one name
cat > "$work/forms.ir" <<'IR'
(module "m" () (() ()) (1 2) ("s" x) ((a b) c))
(function "used_by_main" (ret void) (static) (body (eval (call void &"deep"))))
(function "deep" (ret void) (weak) (body (store int @"glob" (const int 1)) (let %1 (ptr char) $"text")))
(function "main" (ret int) (body (eval (call void &"used_by_main")) (return (const int -1))))
(function "unused" (ret void) (static) (body (eval (call void &"only_unused"))))
(function "only_unused" (ret void) (weak) (body))
(function "ctor" (ret void) (static) (constructor 100) (body))
(function "dtor" (ret void) (static) (destructor) (body))
(function "kept_attr" (ret void) (static) (used) (body))
(function "weak_attr" (ret void) (weak attr) (body))
(function "target" (ret void) (static) (body (eval (call void &"after_target"))))
(function "after_target" (ret void) (static) (body))
(alias "name" "target" alias)
(global "glob" int 4 4 (static) (init (zero 0 4)))
(global "tls" int 4 4 (static) (thread) (init (zero 0 4)))
(global "nobody" int 4 4 (static) (init (zero 0 4)))
(data "text" (const (array 8 (const char))) (string "a \"(b)\" \\"))
(data "unused_text" (const (array 2 (const char))) (string ")"))
(function "_ZN3Foo3barEv" (ret void) (body))
(global "_ZTV3Foo" (array 3 (ptr void)) 24 8 (weak) (init (addr 0 (ptr void) &"virt")))
(function "virt" (ret void) (weak) (body))
(global "_ZTV3Bar" (array 3 (ptr void)) 24 8 (weak) (init (zero 0 24)))
(function "_ZNK2ns3Baz1fEv" (ret void) (body))
(global "_ZTVN2ns3BazE" (array 3 (ptr void)) 24 8 (weak) (init (zero 0 24)))
(function "__nfcxx_ldr_ld" (ret long_double) (static) (body))
(x87-thunk entry "ld" long_double)
(function "uses_ld" (ret void) (body (eval (call void &"ld")) (sevenby eightbyt sevenbz eightbyu)))
(function "twice" (ret void) (static) (body))
(function "twice" (ret void) (body))
IR
printf '' > "$work/empty.ir"
files=("$work/forms.ir" "$work/empty.ir" "$@")
while IFS= read -r f; do files+=("$f"); done < <(find tests -name '*.ir' -type f | sort)
flat=(ruby scripts/pathb-ir-flat.rb)
[ -n "${PATHB_IR_FLAT_BIN:-}" ] && flat=("$PATHB_IR_FLAT_BIN")
jobs=$(nproc 2> /dev/null || echo 4)
check() {
  local i=$1 f=$2
  if ! ruby scripts/pathb-ir-opt.rb --prune-unused "$f" > "$work/$i.want" 2> "$work/$i.err"; then
    # an input pathb-ir-opt.rb refuses must be refused here too
    if "${flat[@]}" --prune-unused "$f" > /dev/null 2>&1; then echo "FAIL $f: pathb-ir-opt.rb refuses it"; else echo "refused"; fi
    return
  fi
  if ! "${flat[@]}" --prune-unused "$f" > "$work/$i.got" 2> "$work/$i.err"; then
    echo "FAIL $f: $(head -n 2 "$work/$i.err")"
  elif ! cmp -s "$work/$i.want" "$work/$i.got"; then
    echo "FAIL $f: the output differs: $(cmp "$work/$i.want" "$work/$i.got" 2>&1)"
  else
    echo "ok"
  fi
}
n=0
for f in "${files[@]}"; do
  while [ "$(jobs -rp | wc -l)" -ge "$jobs" ]; do wait -n; done
  check "$n" "$f" > "$work/$n.res" &
  n=$((n + 1))
done
wait
cat "$work"/*.res | sort | uniq -c
if grep -q '^FAIL' "$work"/*.res; then
  echo "pathb-ir-flat: FAILED"
  exit 1
fi
grep -q 'function "unused"' "$work/0.got" && { echo "FAIL: an unused function was kept"; exit 1; }
echo "pathb-ir-flat: $n files, the same output as pathb-ir-opt.rb"
