#!/usr/bin/env bash
# Compile a PHP program to a native executable through the PHP front end and Path B (docs/notes/php-pathb.md):
#
#   scripts/php-build.sh prog.php [lib.php ...] [--root DIR] [--composer DIR] [--skip-refused] [--defer-missing] [--php-strict-types] [--unbox] [-j N] -o prog [--emit-ir] [--keep DIR]
#
# The first file is the entry; the other files (and every *.php under each --root DIR) are compiled into the program too,
# for include/require and autoloading: each file is a module whose code runs when it is included (docs/notes/php-pathb.md,
# "Whole programs"). --skip-refused leaves out the files the front end refuses or cannot read (including one fails at run time). -j N
# compiles N files at a time. --defer-missing: a call of a PHP library function the runtime does not have is resolved
# when it runs (php's "Call to undefined function" if nothing defines it), not refused, and eval() is an Error when
# it runs. --php-strict-types: the program's types are checked first, over all its files (tools/phpfe/php_check.cpp, "Strict
# types" in docs/notes/php-pathb.md): a value that can only be of a type PHP rejects where it goes fails the build with
# status 4, the type errors on stderr. It also implies --unbox: the scalar local variables of functions (null, bool, int,
# float, by the native types) are kept in registers ("Unboxed variables" in docs/notes/php-pathb.md).
# --composer DIR: a Composer project ("Composer projects" in docs/notes/php-pathb.md), installed (DIR/vendor/autoload.php):
# its own files, the autoloader Composer generated and its packages' autoloaded files are compiled in, by
# tools/phpfe/composer_files.php; the packages' other files are compiled in when the front end takes them. The entry may
# be left out: it is then the first "bin" of DIR/composer.json. It implies --defer-missing (packages call the functions
# of extensions they test for with function_exists).
#
# prog.php --php with php-ast (tools/phpfe/php_ast_dump.php)--> PHP's syntax tree --tools/phpfe (php_lower)--> Path B IR --scripts/pathb-qbe-emit.rb--> QBE IL --build/qbe/qbe--> assembly
#   --cc (with tools/phpfe/runtime)--> prog
#
# --emit-ir prints the IR and stops. --keep DIR keeps the intermediate files (prog.ir, prog.ssa, prog.s) in DIR. The front
# end and the runtime are built into build/phpfe when their sources are newer; QBE is built by scripts/setup-qbe.sh when
# build/qbe/qbe is missing. Exit status 3: the program uses a construct outside the subset (the message names it).
set -euo pipefail
root=$(cd "$(dirname "$0")/.." && pwd)
src=$root/tools/phpfe
build=$root/build/phpfe

in= out= emit_ir=0 keep= skip_refused=0 lower_flags= strict_types=0 jobs=$(nproc 2>/dev/null || echo 4)
extra=() roots=() composer=
while [ $# -gt 0 ]; do
  case "$1" in
    -o) out=$2; shift 2 ;;
    --emit-ir) emit_ir=1; shift ;;
    --keep) keep=$2; shift 2 ;;
    --root) roots+=("$2"); shift 2 ;;
    --composer) composer=$2; shift 2 ;;
    --skip-refused) skip_refused=1; shift ;;
    --defer-missing) lower_flags="$lower_flags --defer-missing"; shift ;;
    --php-strict-types) strict_types=1; lower_flags="$lower_flags --unbox"; shift ;;
    --unbox) lower_flags="$lower_flags --unbox"; shift ;;
    -j) jobs=$2; shift 2 ;;
    -*) echo "php-build: unknown option $1" >&2; exit 2 ;;
    *) if [ -z "$in" ]; then in=$1; else extra+=("$1"); fi; shift ;;
  esac
done
# The Composer project's files (KIND<TAB>PATH: E the entry by its composer.json, R required, P required unless php cannot
# parse it, O optional) and its entry.
composer_list=
if [ -n "$composer" ]; then
  composer_list=$("${PHP:-php}" "$src/composer_files.php" "$composer") || exit 1
  case " $lower_flags " in *" --defer-missing "*) ;; *) lower_flags="$lower_flags --defer-missing" ;; esac
  if [ -z "$in" ]; then
    in=$(printf '%s\n' "$composer_list" | sed -n 's/^E\t//p')
    if [ -z "$in" ]; then
      echo "php-build: $composer/composer.json has no \"bin\": name the entry file" >&2
      exit 2
    fi
  fi
fi
if [ -z "$in" ] || { [ "$emit_ir" -eq 0 ] && [ -z "$out" ]; }; then
  echo "usage: scripts/php-build.sh prog.php [lib.php ...] [--root DIR] [--composer DIR] [--skip-refused] [--defer-missing] [--php-strict-types] [--unbox] [-j N] -o prog [--emit-ir] [--keep DIR]" >&2
  exit 2
fi

mkdir -p "$build"
# Rebuild the front end and the runtime when a source is newer than the product.
stale() {
  local product=$1; shift
  [ -e "$product" ] || return 0
  local f
  for f in "$@"; do [ "$f" -nt "$product" ] && return 0; done
  return 1
}
fe_srcs=("$src"/php_tree.cpp "$src"/php_lower.cpp "$src"/php_lower_main.cpp "$src"/php_tree.hpp "$src"/php_lower.hpp \
  "$src"/php_builtins.inc "$src"/php_constants.inc "$src"/runtime/phprt.h)
if stale "$build/php_lower" "${fe_srcs[@]}"; then
  c++ -std=c++17 -O2 -DPHPFE_AST_DUMP="\"$src/php_ast_dump.php\"" -o "$build/php_lower.tmp.$$" "$src"/php_tree.cpp \
    "$src"/php_lower.cpp "$src"/php_lower_main.cpp
  mv "$build/php_lower.tmp.$$" "$build/php_lower"
fi
if [ "$strict_types" -eq 1 ] && stale "$build/php_check" "$src"/php_tree.cpp "$src"/php_check.cpp "$src"/php_tree.hpp \
  "$src"/php_types.inc "$src"/php_constants.inc; then
  c++ -std=c++17 -O2 -DPHPFE_AST_DUMP="\"$src/php_ast_dump.php\"" -o "$build/php_check.tmp.$$" "$src"/php_tree.cpp \
    "$src"/php_check.cpp
  mv "$build/php_check.tmp.$$" "$build/php_check"
fi
rt_srcs=("$src"/runtime/phprt.c "$src"/runtime/phprt_obj.c "$src"/runtime/phprt.h "$src"/runtime/phprt_int.h "$src"/../common/nfc_rc.h \
  "$src"/runtime/phprt_builtins_more.inc "$src"/runtime/phprt_builtins_sys.inc "$src"/runtime/phprt_builtins_pcre.inc "$src"/runtime/phprt_builtins_json.inc "$src"/runtime/phprt_builtins_lib.inc "$src"/runtime/phprt_gen.inc "$src"/runtime/phprt_fiber.inc "$src"/runtime/phprt_builtins_web.inc "$src"/runtime/phprt_reflect.inc "$src"/runtime/phprt_builtins_ext.inc "$src"/runtime/phprt_builtins_sqlite.inc "$src"/runtime/phprt_builtins_mysqli.inc "$src"/runtime/phprt_builtins_pdo_mysql.inc "$src"/runtime/phprt_builtins_fileinfo.inc "$src"/runtime/phprt_builtins_gd.inc "$src"/runtime/phprt_builtins_curl.inc "$src"/runtime/phprt_http.inc "$src"/runtime/phprt_session.inc "$src"/runtime/phprt_highlight.inc "$src"/runtime/phprt_builtins_openssl.inc "$src"/runtime/phprt_builtins_password.inc "$src"/php_builtins.inc "$src"/php_constants.inc)
if stale "$build/phprt.o" "${rt_srcs[@]}"; then
  cc -std=c11 -O2 -c -o "$build/phprt_core.o.tmp.$$" "$src"/runtime/phprt.c
  cc -std=c11 -O2 -c -o "$build/phprt_obj.o.tmp.$$" "$src"/runtime/phprt_obj.c
  ld -r -o "$build/phprt.o.tmp.$$" "$build/phprt_core.o.tmp.$$" "$build/phprt_obj.o.tmp.$$"
  rm -f "$build/phprt_core.o.tmp.$$" "$build/phprt_obj.o.tmp.$$"
  mv "$build/phprt.o.tmp.$$" "$build/phprt.o"
fi
if stale "$build/driver.o" "$src"/runtime/driver.c "$src"/runtime/phprt.h; then
  cc -std=c11 -O2 -c -o "$build/driver.o.tmp.$$" "$src"/runtime/driver.c
  mv "$build/driver.o.tmp.$$" "$build/driver.o"
fi

# The assembler: tools/qbe-as, built here when it is not there or old, and cc for what it does not take (status 3), for another
# host, and with NFCXX_PATHB_AS=gas. The objects are the same with both. A build that failed is not tried until a source changes.
as_exe=
case "$(uname -s) $(uname -m)" in
  "Linux x86_64" | "Linux aarch64")
    if [ "${NFCXX_PATHB_AS:-}" != gas ]; then
      as_exe=$root/build/qbe-as/qbe-as as_srcs=("$root"/tools/qbe-as/*.cpp "$root"/tools/qbe-as/*.h)
      if stale "$as_exe" "${as_srcs[@]}"; then
        ! stale "$as_exe.failed" "${as_srcs[@]}" || CXX=c++ ruby "$root/scripts/qbe-as.rb" --quiet 2> /dev/null || true
        ! stale "$as_exe" "${as_srcs[@]}" || as_exe=
      fi
    fi ;;
esac
assemble() { # OBJECT SOURCE
  local rc=0
  if [ -n "$as_exe" ]; then
    "$as_exe" -o "$1" "$2" 2> "$1.why" || rc=$?
    if [ "$rc" -ne 0 ] && [ "$rc" -ne 3 ]; then cat "$1.why" >&2; fi
    rm -f "$1.why"
    [ "$rc" -eq 3 ] || return "$rc"
  fi
  cc -c -x assembler -o "$1" "$2"
}

# The classes written in PHP (runtime/spl.php, runtime/reflection.php, runtime/date.php), each compiled once to $build/NAME.o: the
# driver runs them before the program.
preludes=(spl reflection date dom random mysqli fileinfo gd curl)
for p in "${preludes[@]}"; do
  if stale "$build/$p.o" "$src/runtime/$p.php" "${fe_srcs[@]}" "$root"/scripts/pathb-qbe-emit.rb; then
    [ -x "$root/build/qbe/qbe" ] || "$root/scripts/setup-qbe.sh" >&2
    "$build/php_lower" --defer-missing --id "$p" "$src/runtime/$p.php" > "$build/$p.ir.tmp.$$"
    "$root/scripts/mrb.rb" "$root/scripts/pathb-qbe-emit.rb" "$build/$p.ir.tmp.$$" > "$build/$p.ssa.tmp.$$"
    "$root/build/qbe/qbe" -o "$build/$p.s.tmp.$$" "$build/$p.ssa.tmp.$$"
    assemble "$build/$p.o.tmp.$$" "$build/$p.s.tmp.$$"
    rm -f "$build/$p.ir.tmp.$$" "$build/$p.ssa.tmp.$$" "$build/$p.s.tmp.$$"
    mv "$build/$p.o.tmp.$$" "$build/$p.o"
  fi
done

if [ "$emit_ir" -eq 1 ]; then
  if [ "$strict_types" -eq 1 ]; then "$build/php_check" "$in" || exit $?; fi
  exec "$build/php_lower" $lower_flags --id 0 "$in"
fi

[ -x "$root/build/qbe/qbe" ] || "$root/scripts/setup-qbe.sh" >&2

if [ -n "$keep" ]; then
  work=$keep
  mkdir -p "$work"
else
  work=$(mktemp -d "${TMPDIR:-/tmp}/php-build.XXXXXX")
  trap 'rm -rf "$work"' EXIT
fi
# The files: the entry first, then the others (each once, by real path).
list=$work/files.txt
{
  realpath "$in"
  for f in "${extra[@]+"${extra[@]}"}"; do realpath "$f"; done
  for d in "${roots[@]+"${roots[@]}"}"; do find "$(realpath "$d")" -name '*.php' -type f | sort; done
  [ -z "$composer_list" ] || printf '%s\n' "$composer_list" | sed -n 's/^[RPO]\t//p'
} | awk '!seen[$0]++' > "$list"
# the files that are left out when the front end refuses them: the Composer packages' files outside their autoload paths
# and those php cannot parse: the packages' autoloaded files of a newer PHP's syntax
optional=$work/optional.txt parse_optional=$work/parse-optional.txt
if [ -n "$composer_list" ]; then printf '%s\n' "$composer_list" | sed -n 's/^O\t//p'; fi > "$optional"
if [ -n "$composer_list" ]; then printf '%s\n' "$composer_list" | sed -n 's/^P\t//p'; fi > "$parse_optional"
entry=$(head -n 1 "$list")
if [ "$strict_types" -eq 1 ]; then
  "$build/php_check" --files "$list" || exit $?
fi

# The emitter: scripts/mrb.rb's choice (the native build of pathb-qbe-emit.rb when it is fresh, else CRuby), made once here
# rather than by a launcher per file. A choice mrb.rb refuses (NFCXX_MRB_BACKEND=mrbbc and no build) goes to mrb.rb, which
# says why.
# emit_exe and emit_script (none for the native build): two words, as compile_one runs in xargs' shells.
emit_exe=$root/scripts/mrb.rb emit_script=$root/scripts/pathb-qbe-emit.rb
if native=$(ruby -r"$root/scripts/nfcxx-mrbbc" -e 'print NfcxxMrbbc.mrb_exe(ARGV[0]).to_s' "$emit_script" 2>/dev/null); then
  if [ -n "$native" ]; then emit_exe=$native emit_script=; else emit_exe=ruby; fi
fi
# The cache of compiled files (PHPFE_CACHE, build/phpfe/cache by default; empty turns it off, as --keep does): an object
# by the file's path and contents and the tools that compiled it, so a build compiles only the files that changed.
cache=${PHPFE_CACHE-$build/cache}
[ -z "$keep" ] || cache=
toolkey=
if [ -n "$cache" ]; then
  mkdir -p "$cache"
  toolkey=$({ sha1sum "$build/php_lower" "$src/php_ast_dump.php" "$root/scripts/pathb-qbe-emit.rb" "$root/build/qbe/qbe" \
    "$root/scripts/php-build.sh" ${as_exe:+"$as_exe"}; echo "$lower_flags"; "${PHP:-php}" -r 'echo PHP_VERSION, " ", phpversion("ast");'; } |
    sha1sum | cut -c1-40)
fi

# Each file's module id (its symbols' prefix: a hash of its path, the same in every build, so a cached object links as
# it is) and cache key (a hash of the tools, the path and the contents), by one php: N<TAB>ID<TAB>KEY<TAB>PATH.
plan=$work/plan.txt
"${PHP:-php}" -r '$n = 0;
  while (($f = fgets(STDIN)) !== false) {
    $f = rtrim($f, "\n");
    $c = $argv[1] === "" ? false : @file_get_contents($f);
    echo $n++, "\t", "h", substr(sha1($f), 0, 16), "\t", $c === false ? "-" : sha1($argv[1] . "\n" . $f . "\n" . $c), "\t", $f, "\n";
  }' "$toolkey" < "$list" > "$plan"
# the files to compile: those not in the cache
todo=$work/todo.txt
while IFS=$'\t' read -r n id key f; do
  [ -n "$cache" ] && [ "$key" != - ] && [ -f "$cache/$key.o" ] || printf '%s\t%s\t%s\t%s\n' "$n" "$id" "$key" "$f"
done < "$plan" > "$todo"

# One file: php_lower --> IR --> QBE IL --> assembly --> object, in $work/N.*; its status in $work/N.status.
compile_one() {
  local n=$1 id=$2 key=$3 f=$4 st=0
  "$build/php_lower" $lower_flags --id "$id" "$f" > "$work/$n.ir" 2> "$work/$n.err" || st=$?
  if [ "$st" -eq 0 ]; then
    { "$emit_exe" ${emit_script:+"$emit_script"} --string-data "$work/$n.ir" > "$work/$n.ssa" &&
      "$root/build/qbe/qbe" -o "$work/$n.s.tmp" "$work/$n.ssa" &&
      # cvtsi2sd/ss writes only the low part of its register, so it waits for the register's last writer (a false
      # dependency, which QBE's choice of register can put on a loop's critical path): zeroed first, as C compilers do
      sed -E 's/^([[:space:]]*)(cvtsi2s[sd][lq]?) (.+), (%xmm[0-9]+)$/\1xorps \4, \4\n\1\2 \3, \4/' \
        "$work/$n.s.tmp" > "$work/$n.s" &&
      assemble "$work/$n.o" "$work/$n.s"; } 2>> "$work/$n.err" || st=1
    if [ "$st" -eq 0 ] && [ -n "$cache" ] && [ "$key" != - ]; then
      cp "$work/$n.o" "$cache/$key.o.tmp.$$" && mv -f "$cache/$key.o.tmp.$$" "$cache/$key.o"
    fi
    [ -n "$keep" ] || rm -f "$work/$n.ir" "$work/$n.ssa" "$work/$n.s.tmp" "$work/$n.s"
  fi
  echo "$st" > "$work/$n.status"
}
export -f compile_one assemble
export as_exe build root work lower_flags emit_exe emit_script cache keep
xargs -P "$jobs" -d '\n' -n 1 bash -c 'IFS=$(printf "\t") read -r n id key f <<< "$1"; compile_one "$n" "$id" "$key" "$f"' _ < "$todo"

# files.c: the compiled files by path (phprt_files_init) and the entry (phprt_entry).
status=0
objs=()
{
  echo '#include "phprt.h"'
  echo 'void phprt_files_init(void) {'
} > "$work/files.c"
decls=()
while IFS=$'\t' read -r n id key f; do
  obj=$work/$n.o st=0
  if [ -f "$work/$n.status" ]; then read -r st < "$work/$n.status"; else obj=$cache/$key.o; fi
  if [ "$st" -ne 0 ]; then
    if [ "$n" -ne 0 ] && { [ "$skip_refused" -eq 1 ] || grep -qxF -- "$f" "$optional" ||
      { grep -q '^syntax error: ' "$work/$n.err" && grep -qxF -- "$f" "$parse_optional"; }; }; then
      awk -v f="$f" '{ print "php-build: skipped " f ": " $0 }' "$work/$n.err" >&2
    else
      cat "$work/$n.err" >&2
      [ "$status" -ne 0 ] || status=$st
    fi
  else
    objs+=("$obj")
    decls+=("void php_file_$id(PV *, PV *, int, PObj *, PClass *);")
    f_esc=${f//\\/\\\\}
    f_esc=${f_esc//\"/\\\"}
    echo "  phprt_reg_file(\"$f_esc\", php_file_$id);" >> "$work/files.c"
  fi
done < "$plan"
[ "$status" -eq 0 ] || exit "$status"
entry_esc=$(printf '%s' "$entry" | sed 's/\\/\\\\/g; s/"/\\"/g')
{
  echo '}'
  echo "const char phprt_entry[] = \"$entry_esc\";"
} >> "$work/files.c"
# the declarations before their use
{ head -n 1 "$work/files.c"; printf '%s\n' "${decls[@]+"${decls[@]}"}"; tail -n +2 "$work/files.c"; } > "$work/files2.c"
cc -std=c11 -O2 -I "$src/runtime" -c -o "$work/files.o" "$work/files2.c"
# The link: QBE's code is not position-independent, so not a PIE (whose text relocations GNU ld takes 20 seconds over a
# Laravel application's 10000 objects), and by lld (half a second) or gold when the system has one.
ld_flags=(-no-pie)
if command -v ld.lld > /dev/null 2>&1; then ld_flags+=(-fuse-ld=lld)
elif command -v ld.gold > /dev/null 2>&1; then ld_flags+=(-fuse-ld=gold); fi
cc "${ld_flags[@]}" -o "$out" "${objs[@]}" "$work/files.o" "$build/phprt.o" "$build/spl.o" "$build/reflection.o" "$build/date.o" "$build/dom.o" "$build/random.o" "$build/mysqli.o" "$build/fileinfo.o" "$build/gd.o" "$build/curl.o" "$build/driver.o" -lpcre2-8 -lsqlite3 -lmariadb -lmagic -lgd -lwebp -lcurl -luv -lhttp_parser -lcrypto -lcrypt -largon2 -lm
