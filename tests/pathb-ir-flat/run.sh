#!/usr/bin/env bash
# scripts/pathb-ir-flat.rb (the IR as flat arrays) against scripts/pathb-ir-opt.rb: the passes of scripts/pathb-cc.rb, and
# --prune-unused alone, write the same bytes for each IR file of the test suites, for the forms below and for the arguments' files. Exit status 3 of
# pathb-ir-flat.rb (a part of the inliner it does not have) is counted, and checked for the files made here. PATHB_IR_FLAT_BIN names a compiled helper to run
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
# what the inliner does with: a source location (no node, but its names count), always-inline, sections, asm labels, a callee that
# reads its frame, noinline with an empty body, a weak attr, a const result with early returns (in a loop too), an argument that is
# a form (in a statement and in a landing pad), a register that is first named in a pad, a call through a parameter, a by-value
# parameter, a struct result, recursion, and a copy of a copy
cat > "$work/inline.ir" <<'IR'
(function "leaf" (ret int) (params (param %0 "a" int)) (static) (slot "x" int 4 4) (loc "f.c" 3 (at &"never")) (store int $"x" %0) (let %1 int (load int $"x")) (return (add int %1 (const int 1))))
(function "twice" (ret int) (params (param %0 "a" int)) (weak) (let %1 int (call int &"leaf" %0)) (let %2 int (call int &"leaf" %1)) (loc "f.c" 4) (return %2))
(function "always" (ret int) (params (param %0 "a" int)) (always-inline) (weak) (if (lt.s int %0 (const int 3)) (then (eval (call int &"twice" %0)) (goto "out"))) (label "out") (return %0))
(function "in_section" (ret void) (params) (static) (section "init") (eval (call int &"leaf" (const int 7))) (eval (call void &"ext")) (return))
(function "same_section" (ret void) (params) (section "init") (eval (call void &"in_section")) (eval (call void &"in_section")) (return))
(function "asm_goto" (ret int) (params (param %0 "a" int)) (weak) (asm-block "jmp %l[out]" (label "out") (opnd in %0)) (goto "out") (label "out") (return (const int 0)))
(function "asm_imm" (ret void) (params (param %0 "a" int)) (static) (asm-block "nop" (opnd immv %0)) (return))
(function "frame" (ret long) (params) (static) (return (frameaddr 0)))
(function "stub" (ret void) (params (param %0 "p" (ptr void))) (static) (noinline) (slot "p" (ptr void) 8 8) (store (ptr void) $"p" %0) (return))
(function "kept_noinline" (ret void) (params) (static) (noinline) (eval (call void &"ext")) (return))
(function "weak_attr" (ret void) (params) (weak attr) (return))
(function "early" (ret (const int)) (params (param %0 "n" int)) (static) (slot "i" int 4 4) (if (eq int %0 (const int 0)) (then (return (const int 9)))) (loop (body (let %1 int (load int $"i")) (switch %1 (case 1 (return %1))) (if (lt.s int %0 %1) (then (return %0)))) (step (store int $"i" %0))) (return))
(function "early_void" (ret void) (params (param %0 "n" int)) (static) (if %0 (then (return))) (loop (body (if %0 (then (return)))) (step)) (eval (call void &"ext")))
(function "through" (ret void) (params (param %0 "f" (ptr (func void)))) (static) (eval (call void %0)) (return))
(function "by_value" (ret int) (params (param %0 "s" (byval (struct "S") 12 4))) (static) (let %1 (ptr int) (offset %0 4)) (let %2 int (load int %1)) (return %2))
(function "make" (ret void) (params (sret %0 (struct "S")) (param %1 "v" int)) (static) (store int %0 %1) (return))
(function "hidden" (ret void) (params (param %0 "r" (ptr int) (hidden-result))) (static) (store int %0 (const int 1)) (return))
(function "wrong_type" (ret long) (params) (static) (return (const long 1)))
(function "self" (ret int) (params (param %0 "n" int)) (static) (let %1 int (call int &"self" %0)) (return %1))
(function "catches" (ret int) (params (param %0 "v" int)) (static) (slot "eh.exc" (ptr void) 8 8) (slot "eh.sel" long 8 8) (slot "r" int 4 4) (eh-types @"_ZTIi" "0") (eh-state 1) (eval (call void &"ext")) (eh-state 0) (goto "end") (label "end") (let %1 int (load int $"r")) (return %1) (eh-pad 1 1 (1 2) (eh-state 0) (let %2 (ptr void) (load (ptr void) $"eh.exc")) (store int $"r" %0) (if (eq long (eh-tid 1) %1) (then (goto "end"))) (eh-resume %2)) (eh-pad 2 0 () (let %3 (ptr void) (load (ptr void) $"eh.exc")) (eval (call int &"leaf" %0)) (eh-resume %3)))
(function "never_throws" (ret void) (params) (static) (eh-noexcept) (eval (call void &"ext")) (return))
(function "quiet" (ret void) (params) (static) (eh-noexcept) (eval (call void &"free" (null))) (return))
(function "main" (ret int) (params) (slot "s" (struct "S") 12 4) (eh-types @"_ZTIl")
 (let %0 int (call int &"twice" (const int 5))) (let %1 int (call int &"always" %0)) (eval (call void &"in_section"))
 (let %2 int (call int &"asm_goto" %1)) (eval (call void &"asm_imm" (const int 4))) (let %3 long (call long &"frame"))
 (eval (call void &"stub" (addr 0 (ptr void) @"g"))) (eval (call void &"kept_noinline")) (eval (call void &"weak_attr"))
 (let %4 int (call int &"early" (add int %2 (const int 2)))) (eval (call int &"early" %4)) (eval (call void &"early_void" %4))
 (eval (call void &"through" &"stub")) (eval (call void &"through" &"never_throws"))
 (let %5 int (call int &"by_value" (byval (struct "S") $"s"))) (eval (call int &"by_value" (byval (struct "S") %3)))
 (eval (call void &"make" (sret (struct "S") $"s") %5)) (eval (call void &"make" $"s" %5)) (eval (call int &"wrong_type"))
 (let %6 int (call int &"self" %5)) (eval (call int &"leaf")) (eval (call int &"missing" %6))
 (loop (body (block (let %7 int (call int &"catches" (const int 8))) (let %8 int (call int &"catches" %7)))) (step (eval (call void &"never_throws"))))
 (eval (call void &"quiet")) (eval (call void &"hidden" $"s")) (eval (call int &"leaf" %6)) (return %6))
(global "g" int 4 4 (init (zero 0 4)))
IR
# what --parts cuts: names of each kind and linkage used across parts, objects that need a declaration there (thread-local, weak, in a
# section, with an initializer that is not supported), an alias, an entry thunk, -g's locations in the middle and at the end of a form
cat > "$work/parts.ir" <<'IR'
(ir-module "m" (layout (pointer 8)))
(abi-type "S" 8 4)
(declare "ext" (weak))
(global "g_static" int 4 4 (static) (init (zero 0 4)))
(global "g_tls" int 4 4 (static) (thread) (init (zero 0 4)))
(global "g_weak" (array 2 int) 8 4 (weak) (init (addr 0 (ptr void) &"f3")))
(global "g_attr" int 4 4 (weak attr) (init (zero 0 4)))
(global "g_sect" int 4 4 (section "s (static)") (init (zero 0 4)))
(global "g_bad" int 4 4 (unsupported init "x"))
(global "g_ext" int 4 4 (extern))
(global "g_here" int 4 4 (static) (init (zero 0 4)))
(data "text" (const (array 13 (const char))) (string "@\"g_bad\" (weak"))
(function "f0" (ret int) (params (param %0 "a" int)) (static) (loc "f.c" 3) (store int @"g_here" %0) (eval (call int &"f3" %0)) (return %0))
(function "f1" (ret int) (params) (noinline) (static) (let %12 int (load int @"g_static")) (loc "a \"b\".c" 12) (eval (call int &"f0" %12)) (return %12))
(function "f2" (ret int) (params) (weak) (block (let %0 int (load int @"g_tls")) (loc "f.c" 4)) (eval (call int &"f1")) (store int @"g_weak" %0) (return %0))
(function "f3" (ret int) (params (param %0 "a" int)) (static) (slot "x" int 4 4) (eval (call int &"f3" @"text")) (store int @"g_sect" (load int @"g_attr")) (return %0))
(function "f4" (ret int) (params) (eval (call long_double &"ld")) (eval (call int &"f2")) (eval (call int &"f3" @"g_bad")) (store int @"g_ext" (load int @"__curr_eh_stack_entry")) (return (const int -1)))
(function "ld" (ret long_double) (static) (params) (eval (call void &"ext" @"text")) (return))
(x87-thunk entry "ld" long_double)
(x87-thunk call "other" long_double)
(alias "f4_too" "f4" alias)
IR
# parts of the inliner that are not there
printf '(function "f" (ret void) (params) (eh-spec 1) (return))\n' > "$work/unsupported.ir"
printf '' > "$work/empty.ir"
# the front end's layout (a form of the module starts a line, its children are indented), which FlatPrefilter reads the unused
# definitions out of before the module is parsed: a static and a weak function that nothing names, one that only an unused one
# names, a (static) that is not the function's own child, a name that only a string of bytes spells, a parenthesis and a quote in
# a string, a global and a data on one line, a vtable, an alias, an x87 thunk, two forms of one name
cat > "$work/layout.ir" <<'IR'
(ir-module "m.cpp" (layout (int 4)))
(function "main"
  (ret int)
  (params)
  (eval (call void &"used_static"))
  (eval (call (ptr char) &"puts" $"text"))
  (return (const int 0)))
(function "used_static"
  (ret void)
  (params)
  (static)
  (store int @"glob" (const int 1))
  (eval (call void &"reached_weak")))
(function "reached_weak"
  (ret void)
  (params)
  (weak)
  (return))
(function "unused_static"
  (ret void)
  (params)
  (static)
  (eval (call void &"only_from_unused")))
(function "only_from_unused"
  (ret void)
  (params)
  (weak)
  (return))
(function "external_with_inner_static"
  (ret void)
  (params)
  (block
    (static)
    (return)))
(function "ctor"
  (ret void)
  (params)
  (static)
  (constructor 100)
  (return))
(function "weak_attr"
  (ret void)
  (params)
  (weak attr)
  (return))
(function "target"
  (ret void)
  (params)
  (static)
  (return))
(alias "name" "target" alias)
(global "glob" int 4 4 (static) (init (zero 0 4)))
(global "nobody" int 4 4 (static) (init (zero 0 4)))
(data "text" (const (array 16 (const char))) (string "unused_static \"(\" \\"))
(data "unused_text" (const (array 2 (const char))) (string ")"))
(function "_ZN3Foo3barEv"
  (ret void)
  (params)
  (return))
(global "_ZTV3Foo" (array 3 (ptr void)) 24 8 (weak) (init (addr 0 (ptr void) &"virt")))
(function "virt"
  (ret void)
  (params)
  (weak)
  (return))
(global "_ZTV3Bar" (array 3 (ptr void)) 24 8 (weak) (init (zero 0 24)))
(function "__nfcxx_ldr_ld"
  (ret long_double)
  (params)
  (static)
  (return))
(x87-thunk entry "ld" long_double)
(function "twice"
  (ret void)
  (params)
  (static)
  (return))
(function "twice"
  (ret void)
  (params)
  (return))
IR
files=("$work/forms.ir" "$work/inline.ir" "$work/unsupported.ir" "$work/empty.ir" "$work/layout.ir" "$@")
while IFS= read -r f; do files+=("$f"); done < <(find tests -name '*.ir' -type f | sort)
flat=(ruby scripts/pathb-ir-flat.rb)
[ -n "${PATHB_IR_FLAT_BIN:-}" ] && flat=("$PATHB_IR_FLAT_BIN")
jobs=$(nproc 2> /dev/null || echo 4)
compare() {  # I FILE OPTIONS...: one line, the outcome
  local i=$1 f=$2 rc
  shift 2
  if ! ruby scripts/pathb-ir-opt.rb "$@" "$f" > "$work/$i.want" 2> "$work/$i.err"; then
    # an input pathb-ir-opt.rb refuses must be refused here too
    if "${flat[@]}" "$@" "$f" > /dev/null 2>&1; then echo "FAIL $f ($*): pathb-ir-opt.rb refuses it"; else echo "refused"; fi
    return
  fi
  "${flat[@]}" "$@" "$f" > "$work/$i.got" 2> "$work/$i.err"
  rc=$?
  if [ $rc = 3 ]; then
    case $f in
      */unsupported.ir | tests/*) echo "not supported" ;;
      *) echo "FAIL $f ($*): $(head -n 1 "$work/$i.err")" ;;
    esac
  elif [ $rc != 0 ]; then
    echo "FAIL $f ($*): $(head -n 2 "$work/$i.err")"
  elif ! cmp -s "$work/$i.want" "$work/$i.got"; then
    echo "FAIL $f ($*): the output differs: $(cmp "$work/$i.want" "$work/$i.got" 2>&1)"
  else
    echo "ok"
  fi
}
check() {
  case $2 in */forms.ir) ;; *) compare "$1.i" "$2" --prune-unused --strip-leaf-eh --inline --hoist-pure --scope-facts --max-caller=30000 --big-caller=6000 --shrink-eh-frames ;; esac   # as the driver has it
  case $2 in
    tests/pathb-ir-opt/* | */inline.ir) compare "$1.c" "$2" --strip-leaf-eh --hoist-pure --shrink-eh-frames ;;   # (their cases, as written)
  esac
  case $2 in   # --big-caller with every caller over it: only the tiny callees and those that must be inlined are taken
    tests/pathb-ir-opt/*) compare "$1.b" "$2" --inline --big-caller=1
      # --unit-budgets and --drop-imported: the functions go to three units in turn, and every third is an imported copy
      sed -n 's/^(function "\([^"]*\)".*/\1/p' "$2" | awk -v u="$work/$1.units" -v d="$work/$1.imp" '{ print (NR % 5 == 4 ? "0,1" : NR % 3) "\t" $0 > u; if (NR % 3 == 2) print > d }'
      touch "$work/$1.units" "$work/$1.imp"
      compare "$1.u" "$2" --prune-unused --inline --scope-facts --unit-budgets="$work/$1.units"
      compare "$1.d" "$2" --prune-unused --inline --scope-facts --drop-imported="$work/$1.imp" ;;
  esac
  case $2 in
    tests/* | */forms.ir) ;;   # (forms.ir: functions with no params, which the inliner does not take)
    *)
      compare "$1.a" "$2" --prune-unused --inline --max-callee=0 --max-growth=0 --tiers=
      compare "$1.b" "$2" --prune-unused --inline --max-growth=1.0 --max-callee=40 --max-tiny=0 --max-depth=2
      compare "$1.p" "$2" --prune-unused --inline --max-plain-growth=0.5
      ;;
  esac
  compare "$1" "$2" --prune-unused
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
# FlatPrefilter leaves out what it may and nothing else, and reads all of a text that is not laid out as it knows
cat > "$work/prefilter.rb" <<'RB'
$pathb_ir_flat_lib = true
load "scripts/pathb-ir-flat.rb"
text = File.read(ARGV[0])
kept = FlatPrefilter.new.run(text)
abort("layout.ir: nothing was left out") if kept.nil?
gone = %w[unused_static only_from_unused nobody unused_text _ZTV3Bar].reject { |n| kept.include?("\"#{n}\"") || n == "unused_static" }
abort("layout.ir: left out #{gone.join(" ")}") unless gone.length == 4 && !kept.include?("(function \"unused_static\"")
%w[main used_static reached_weak external_with_inner_static ctor weak_attr target glob text _ZN3Foo3barEv _ZTV3Foo virt
   __nfcxx_ldr_ld twice].each do |n|
  abort("layout.ir: #{n} was left out") unless kept.include?("(function \"#{n}\"") || kept.include?("(global \"#{n}\"") || kept.include?("(data \"#{n}\"")
end
abort("layout.ir: one twice") unless kept.scan("(function \"twice\"").length == 2
# another layout is read whole: a child that starts a line, a word that starts a line, a quote that is not closed
["(function \"a\"\n(ret void)\n  (static))\n(function \"b\"\n  (static))\n", "(function \"a\"\n  (static))\n; note\n(function \"b\"\n  (static))\n",
 "(function \"a\"\n  (static)\n  (x \"))\n(function \"b\"\n  (static))\n"].each do |t|
  abort("read in part: #{t.inspect}") unless FlatPrefilter.new.run(t).nil?
end
RB
ruby "$work/prefilter.rb" "$work/layout.ir" || { echo "FAIL: FlatPrefilter"; exit 1; }
NFCXX_IR_FLAT_PREFILTER=0 "${flat[@]}" --prune-unused "$work/layout.ir" | cmp -s - "$work/4.got" ||
  { echo "FAIL: NFCXX_IR_FLAT_PREFILTER=0 changes the output"; exit 1; }
# the hand-written callees are inlined
grep -q '"r.i[0-9]*"' "$work/1.a.got" && grep -q 'eh-resume-outer' "$work/1.a.got" && grep -q '"inl.done.i' "$work/1.a.got" ||
  { echo "FAIL: inline.ir was not inlined"; exit 1; }
# and the other passes found something to do
cat "$work"/*.got | grep -q '"pc.v.1"' || { echo "FAIL: no pure call was memoised"; exit 1; }
for x in "--strip-leaf-eh strip_leaf_eh" "--shrink-eh-frames strip_kind1"; do
  f=tests/pathb-ir-opt/${x#* }.ir
  "${flat[@]}" "${x% *}" "$f" > "$work/eh.got" && "${flat[@]}" --prune-unused "$f" > "$work/eh.none" || exit 1
  cmp -s "$work/eh.got" "$work/eh.none" && { echo "FAIL: ${x% *} did nothing on $f"; exit 1; }
done
# --merge-functions (not in pathb-ir-opt.rb): in merge.ir, NAME_A and NAME_B are the same function but for a pointee's type (get,
# call, rec, taken, text, stat), or differ in what a program can see: a static variable, their own address, a width, a size, a
# volatile, a function type, a definition that another object can replace or call
"${flat[@]}" --prune-unused --merge-functions tests/pathb-ir-flat/merge/merge.ir > "$work/merge.got" || exit 1
for x in get call rec taken text stat; do
  [ "$(grep '^(function "main"' "$work/merge.got" | grep -o "&\"${x}_A\" %0" | wc -l)" = 2 ] || { echo "FAIL: ${x}_B was not merged"; exit 1; }
done
for x in self local attr ext width size vol fn; do
  grep '^(function "main"' "$work/merge.got" | grep -q "&\"${x}_B\" %0" || { echo "FAIL: ${x}_B was merged"; exit 1; }
done
# with -g's lines, which differ, the same functions are merged
awk '/^\(function/ { gsub(/\(return/, "(loc 1 " NR ") (return"); sub(/\(let/, "(loc 1 " NR + 100 ") (let") } { print }' \
  tests/pathb-ir-flat/merge/merge.ir > "$work/lines.ir"
"${flat[@]}" --prune-unused --merge-functions "$work/lines.ir" | sed -E 's/ \(loc [0-9]+ [0-9]+\)//g' > "$work/lines.got" || exit 1
cmp -s "$work/lines.got" "$work/merge.got" || { echo "FAIL: --merge-functions depends on the lines"; exit 1; }
grep -q '^(function "get_B"' "$work/merge.got" && { echo "FAIL: get_B is still there"; exit 1; }
grep '^(function "main"' "$work/merge.got" | grep -q '@"where" &"taken_B"' && grep -q '^(function "taken_B"' "$work/merge.got" ||
  { echo "FAIL: an address changed"; exit 1; }
# --parts=N: the files that scripts/pathb-lto-split.rb makes of the module that is written without it
cut() {  # I FILE N MIN MINTOTAL: one line, the outcome
  local d=$work/parts$1 f=$2 a b g
  mkdir "$d"
  "${flat[@]}" --prune-unused "$f" > "$d/whole" 2> /dev/null || { echo "refused"; return; }
  a=$(ruby scripts/pathb-lto-split.rb --parts="$3" --min="$4" --min-total="$5" --prefix="$d/a" "$d/whole" 2> /dev/null) || a=0
  "${flat[@]}" --prune-unused --parts="$3" --min="$4" --min-total="$5" --prefix="$d/b" "$f" > "$d/out" 2> /dev/null || { echo "FAIL $f: --parts"; return; }
  b=$(cat "$d/b.count" 2> /dev/null || echo 0)
  if [ "$a" != "$b" ]; then echo "FAIL $f: $b parts, not $a"; return; fi
  if [ "$b" = 0 ]; then
    if cmp -s "$d/whole" "$d/out"; then echo "one module"; else echo "FAIL $f: --parts changed the module"; fi
    return
  fi
  [ -s "$d/out" ] && { echo "FAIL $f: the parts and the module"; return; }
  for g in "$d"/a*; do
    cmp -s "$g" "$d/b${g#"$d/a"}" || { echo "FAIL $f: part ${g#"$d/a"} differs"; return; }
  done
  echo "parts"
}
i=0
for f in "$work/parts.ir" "$work/forms.ir" "$work/empty.ir" tests/pathb-ir/*.ir; do
  while [ "$(jobs -rp | wc -l)" -ge "$jobs" ]; do wait -n; done
  { cut "$i" "$f" 3 1 0; [ "$i" != 0 ] || { cut a "$f" 9 1 0; cut b "$f" 3 200 0; cut c "$f" 3 1 100000; }; } > "$work/$i.cut" &
  i=$((i + 1))
done
wait
cat "$work"/*.cut | sort | uniq -c
if grep '^FAIL' "$work"/*.cut || [ "$(sed -n 1,2p "$work/0.cut" | sort -u)" != parts ] || [ "$(tail -n 1 "$work/0.cut")" != "one module" ]; then
  echo "pathb-ir-flat: --parts: FAILED"
  exit 1
fi
grep -q '^(x87-thunk entry' "$work"/parts0/b[012].ir || { echo "FAIL: parts.ir has no entry thunk left"; exit 1; }
# (parts of one or two functions: f2 uses g_tls of the first part, and only f0, in it, uses g_here)
grep -qx g_tls "$work/partsa/b0.globalize" && grep -q '^(global "g_tls" int 4 4 (thread) (extern))$' "$work"/partsa/b[1-5].ir &&
  grep -qx f3 "$work/partsa/b.localize" && ! grep -q g_here "$work/partsa/b.localize" || { echo "FAIL: the names across parts"; exit 1; }
# --jobs=N: N processes write the parts, and the files are those of one
mkdir "$work/partsj"
"${flat[@]}" --prune-unused --parts=9 --min=1 --min-total=0 --jobs=3 --prefix="$work/partsj/b" "$work/parts.ir" > /dev/null ||
  { echo "FAIL: --parts with --jobs"; exit 1; }
[ "$(cd "$work/partsj" && ls | wc -l)" = "$(cd "$work/partsa" && ls b* | wc -l)" ] || { echo "FAIL: --jobs=3: other files"; exit 1; }
for g in "$work"/partsa/b*; do
  cmp -s "$g" "$work/partsj/${g##*/}" || { echo "FAIL: --jobs=3: ${g##*/} differs"; exit 1; }
done
# The lanes (FlatLanes, read_lanes: a compiled helper with worker threads; anything else reads and measures in one go): every
# file read in pieces of any size by 4 lanes (its unused definitions left out by them first, FlatPrefilter), and its parts
# measured by them, gives what one reader gives. (The parts written by lanes are the --jobs=3 ones above.) So do the
# inliner's first walk of the functions and the tables of --hoist-pure, which lanes make for a file of any size here.
lanes_bad=0
for f in "$work/parts.ir" "$work/forms.ir" tests/pathb-ir/*.ir; do
  "${flat[@]}" --prune-unused --inline --hoist-pure "$f" > "$work/one.out" 2> /dev/null; a=$?
  "${flat[@]}" --prune-unused --inline --hoist-pure --jobs=4 --lanes-min=1 "$f" > "$work/lanes.out" 2> /dev/null; b=$?
  if [ "$a" != "$b" ] || ! cmp -s "$work/one.out" "$work/lanes.out"; then echo "FAIL $f: --jobs=4 --lanes-min=1 ($a, $b)"; lanes_bad=1; fi
done
[ "$lanes_bad" = 0 ] || exit 1
echo "pathb-ir-flat: $n files, the same output as pathb-ir-opt.rb"
