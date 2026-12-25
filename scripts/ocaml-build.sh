#!/usr/bin/env bash
# OCaml -> native executable through the Path B IR (docs/notes/ocaml-pathb.md).
#
#   scripts/ocaml-build.sh prog.ml [more.ml ...] -o prog      ocamlc compiles and links the sources (in this order)
#   scripts/ocaml-build.sh prog.byte -o prog                   an executable ocamlc already wrote
#   scripts/ocaml-build.sh --emit-ir prog.ml                    print the IR (one module) on stdout
#   options: --keep (keep the work directory, named on stderr), -j N (parallel emit/qbe jobs),
#            --ocamlc-flag F (passed to ocamlc, repeatable)
#
# Pipeline: ocamlc -> bytecode executable -> tools/ocamlbc/ocaml_lower (IR modules + data file) ->
# scripts/pathb-qbe-emit.rb -> tools/pathb-cg -> cc, linked with tools/ocamlbc/runtime/ocamlrt.c (ocamlrt_ox.c for OxCaml) and libcamlrun.a.
# Exit status: 1 for a compile error of ocamlc (its message on stderr), 3 for a refusal of the front end.
set -euo pipefail
root=$(cd "$(dirname "$0")/.." && pwd)
OCAMLC=${OCAMLC:-ocamlc}
out=a.out
emit_ir=0
keep=${NFCXX_KEEP_INTERMEDIATES:-0}
jobs=$(nproc 2>/dev/null || echo 4)
inputs=()
oflags=()
while [ $# -gt 0 ]; do
  case $1 in
    -o) out=$2; shift 2 ;;
    --emit-ir) emit_ir=1; shift ;;
    --keep) keep=1; shift ;;
    -j) jobs=$2; shift 2 ;;
    --ocamlc-flag) oflags+=("$2"); shift 2 ;;
    -O0|-O1|-O2|-O3|-Os|-g|-w) shift ;;
    -*) echo "ocaml-build: unknown option $1" >&2; exit 2 ;;
    *) inputs+=("$1"); shift ;;
  esac
done
[ ${#inputs[@]} -gt 0 ] || { echo "usage: $0 prog.ml [more.ml ...] -o prog" >&2; exit 2; }
command -v "$OCAMLC" >/dev/null || { echo "ocaml-build: $OCAMLC not found (OCaml 4.14 or OxCaml is needed)" >&2; exit 2; }
ver=$("$OCAMLC" -version)
# Two flavors: OCaml 4.14 and OxCaml (5.4.0+ox, Jane Street's branch), each with its own runtime file.
case $ver in
  4.14.*) rtsrc=ocamlrt; libs=(-lm -ldl) ;;
  # OxCaml's libcamlrun.a is not position independent.
  *+ox*) rtsrc=ocamlrt_ox; read -r -a libs <<< "$("$OCAMLC" -config-var bytecomp_c_libraries) -no-pie" ;;
  *) echo "ocaml-build: refused: ocamlc $ver; this front end reads OCaml 4.14 or OxCaml bytecode" >&2; exit 3 ;;
esac
stdlib=$("$OCAMLC" -where)

build=$root/build/ocamlbc
mkdir -p "$build"
lower=$build/ocaml_lower
if [ ! -x "$lower" ] || [ "$root/tools/ocamlbc/ocaml_lower.cpp" -nt "$lower" ]; then
  c++ -std=c++17 -O2 -o "$lower.tmp" "$root/tools/ocamlbc/ocaml_lower.cpp"
  mv "$lower.tmp" "$lower"
fi
# The runtime object depends on the compiler's headers: one per flavor and stdlib directory.
rt=$build/$rtsrc-$(printf %s "$stdlib" | cksum | cut -d' ' -f1).o
if [ ! -f "$rt" ] || [ "$root/tools/ocamlbc/runtime/$rtsrc.c" -nt "$rt" ]; then
  cc -O2 -c -I"$stdlib" -DOCRT_STDLIB_DIR="\"$stdlib\"" -o "$rt.tmp.o" "$root/tools/ocamlbc/runtime/$rtsrc.c"
  mv "$rt.tmp.o" "$rt"
fi

work=$(mktemp -d "${TMPDIR:-/tmp}/ocaml-build.XXXXXX")
if [ "$keep" = 1 ]; then
  echo "ocaml-build: intermediates in $work" >&2
else
  trap 'rm -rf "$work"' EXIT
fi

case ${inputs[0]} in
  *.ml)
    # ocamlc runs in the work directory on copies, so the sources' directories get no .cm* files; an interface
    # NAME.mli next to NAME.ml is compiled before it, as a build of the sources in place would.
    srcs=()
    for f in "${inputs[@]}"; do
      case $f in *.ml) ;; *) echo "ocaml-build: $f: one bytecode executable, or .ml sources" >&2; exit 2 ;; esac
      cp "$f" "$work/"
      if [ -f "${f%.ml}.mli" ]; then cp "${f%.ml}.mli" "$work/"; srcs+=("$(basename "${f%.ml}.mli")"); fi
      srcs+=("$(basename "$f")")
    done
    (cd "$work" && "$OCAMLC" ${oflags[@]+"${oflags[@]}"} -o prog.byte "${srcs[@]}") || exit 1
    byte=$work/prog.byte
    name=$(basename "${inputs[-1]}") ;;
  *)
    [ ${#inputs[@]} -eq 1 ] || { echo "ocaml-build: one bytecode executable, or .ml sources" >&2; exit 2; }
    byte=${inputs[0]}
    name=$(basename "$byte") ;;
esac

if [ "$emit_ir" = 1 ]; then
  "$lower" "$byte" --name "$name" --data "$work/data.c"
  exit $?
fi

mkdir -p "$work/ir"
"$lower" "$byte" --name "$name" --data "$work/data.c" --parts "$work/ir" --trailer "$work/trailer" || exit $?
emit() {
  local ir=$1
  "$root/scripts/mrb.rb" "$root/scripts/pathb-qbe-emit.rb" "$ir" > "$ir.ssa" || return 1
  "$codegen" "$ir.ssa" > "$ir.s" || return 1
}
export -f emit
codegen=$(ruby "$root/scripts/pathb-cg.rb")
export root codegen
ls "$work"/ir/*.ir | xargs -P "$jobs" -I{} bash -c 'emit {}' || { echo "ocaml-build: emitting the IR failed" >&2; exit 1; }
cc -o "$work/linked" "$work"/ir/*.ir.s "$work/data.c" "$rt" "$stdlib/libcamlrun.a" "${libs[@]}"
# The debug events go after the ELF image, in a bytecode trailer the runtime reads from its own executable.
cat "$work/linked" "$work/trailer" > "$out.tmp.$$"
chmod +x "$out.tmp.$$"
mv "$out.tmp.$$" "$out"
