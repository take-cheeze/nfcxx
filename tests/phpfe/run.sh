#!/usr/bin/env bash
# The PHP front end (tools/phpfe, docs/notes/php-pathb.md) against the reference interpreter, php 8.3 (`php` on PATH, or
# PHP=...). Every program is lowered to Path B IR, emitted to QBE IL by scripts/pathb-qbe-emit.rb, assembled by
# tools/pathb-cg and linked with tools/phpfe/runtime (scripts/php-build.sh does these steps), then run:
#   run/*.php      stdout and the exit status must equal php's.
#   progs/*/       the same for a program of several files (main.php, with every *.php of the directory compiled in).
#   composer/app   a Composer project whose packages are composer/packages/* (path repositories, no network): installed by
#                  `composer` (skipped without it), built with php-build.sh --composer and, with an authoritative
#                  classmap, by `nfcxx composer.json`; its bin's stdout and status must equal php's both times.
#   rterr/*.php    a runtime error: stdout and the status (255) must equal php's, and the first line of stderr must
#                  equal php's (the file and line it names included).
#   refused/*.php  outside the subset: php_lower must exit 3 with "refused: " on stderr and nothing on stdout.
#   serve/        prog --serve against php -S: the same responses to the same HTTP requests (serve_check.sh).
#   typeerr/*.php  --php-strict-types (tools/phpfe/php_check.cpp): exactly the type errors the file marks, `// error: MESSAGE`
#                  on their lines; and none in run/ and progs/, which run as php runs them.
# Also checked: the .php route of ./nfcxx (scripts/nfcxx-php.rb), and the builtin table (tools/phpfe/php_builtins.inc) names only functions php has.
# Exit 77 (skip) when php, or its php-ast extension, is not installed.
set -u
shopt -s nullglob
root=$(cd "$(dirname "$0")/../.." && pwd)
dir=$root/tests/phpfe
php=${PHP:-php}
if ! command -v "$php" > /dev/null 2>&1; then
  echo "phpfe: skipped (no php; set PHP to a PHP 8.3 CLI)"
  exit 77
fi
# The front end parses with PHP's own parser through the php-ast extension (tools/phpfe/php_ast_dump.php).
if ! "$php" -r 'exit(extension_loaded("ast") ? 0 : 1);' 2> /dev/null; then
  echo "phpfe: skipped (php has no php-ast extension; install php8.3-ast or php-ast)"
  exit 77
fi
work=${TMPDIR:-/tmp}/phpfe.$$
mkdir -p "$work"
trap 'rm -rf "$work"' EXIT
# The reference runs without a php.ini, so its settings are the defaults the runtime follows (display_errors off,
# precision 14, serialize_precision -1).
# Load shared modules that -n drops when the reference PHP has them. Load pdo_sqlite after pdo.
exts=
for e in mbstring ctype iconv dom pdo pdo_sqlite fileinfo gd; do
  if ! "$php" -n $exts -r "exit(extension_loaded('$e') ? 0 : 1);" 2> /dev/null &&
    "$php" -n $exts -d extension=$e -r "exit(extension_loaded('$e') ? 0 : 1);" 2> /dev/null; then
    exts="$exts -d extension=$e"
  fi
done
ref() { "$php" -n $exts -d error_reporting=22527 -d display_errors=0 -d log_errors=1 "$@"; }

# Build the front end and the runtime once (scripts/php-build.sh rebuilds them when stale).
"$root/scripts/php-build.sh" --emit-ir "$dir/run/arith.php" > /dev/null || { echo "phpfe: the front end does not build"; exit 1; }

fail=0
n=0
# run/*.php, built as is and with --unbox (scalar local variables in registers): the output must be php's both times.
nu=0
for mode in plain unbox; do
  flags=
  [ "$mode" = unbox ] && flags=--unbox
  for f in "$dir"/run/*.php; do
    base=$(basename "$f" .php)
    [ "$mode" = unbox ] && base=${base}_unbox
    if ! "$root/scripts/php-build.sh" "$f" $flags -o "$work/$base" 2> "$work/$base.err"; then
      echo "FAIL $base: $(head -3 "$work/$base.err")"
      fail=1
      continue
    fi
    if [ "$mode" = unbox ]; then nu=$((nu + 1)); else n=$((n + 1)); fi
    (cd "$dir/run" && "$work/$base" > "$work/$base.got" 2> /dev/null); gs=$?
    (cd "$dir/run" && ref "$f" > "$work/$base.want" 2> /dev/null); ws=$?
    if [ "$gs" -ne "$ws" ] || ! cmp -s "$work/$base.want" "$work/$base.got"; then
      echo "FAIL $base: status $gs (php $ws)"
      diff -a "$work/$base.want" "$work/$base.got" | head -10
      fail=1
    fi
  done
done

# progs/NAME/main.php: a program of several files (include, autoloading), every *.php under progs/NAME compiled in.
for d in "$dir"/progs/*/; do
  base=prog_$(basename "$d")
  if ! "$root/scripts/php-build.sh" "$d/main.php" --root "$d" -o "$work/$base" 2> "$work/$base.err"; then
    echo "FAIL $base: $(head -3 "$work/$base.err")"
    fail=1
    continue
  fi
  n=$((n + 1))
  (cd "$d" && "$work/$base" > "$work/$base.got" 2> /dev/null); gs=$?
  (cd "$d" && ref main.php > "$work/$base.want" 2> /dev/null); ws=$?
  if [ "$gs" -ne "$ws" ] || ! cmp -s "$work/$base.want" "$work/$base.got"; then
    echo "FAIL $base: status $gs (php $ws)"
    diff -a "$work/$base.want" "$work/$base.got" | head -10
    fail=1
  fi
done

# composer/: a Composer project, installed in $work (path repositories, packagist off), built as php-build.sh --composer
# builds it, then by the driver with an authoritative classmap. The packages' files outside their autoload paths that the
# front end refuses are left out (build.php, classes/Excluded), and so is an autoloaded file php cannot parse
# (src/bootstrap85.php); their tests/ and hidden directories (tools/.phpstan) are not compiled at all.
nc=0
if command -v composer > /dev/null 2>&1; then
  cw=$work/composer
  mkdir -p "$cw"
  cp -r "$dir/composer/app" "$dir/composer/packages" "$cw/"
  if ! (cd "$cw/app" && COMPOSER_HOME=$cw/home composer install --no-interaction --quiet --no-plugins) > "$cw/install.log" 2>&1; then
    echo "FAIL composer install: $(head -3 "$cw/install.log")"
    fail=1
  else
    for mode in psr4 authoritative; do
      if [ "$mode" = psr4 ]; then
        "$root/scripts/php-build.sh" --composer "$cw/app" -o "$cw/prog_$mode" 2> "$cw/$mode.err"; st=$?
      else
        (cd "$cw/app" && COMPOSER_HOME=$cw/home composer dump-autoload --classmap-authoritative --no-interaction --quiet) &&
          "$root/nfcxx" "$cw/app/composer.json" -o "$cw/prog_$mode" 2> "$cw/$mode.err"; st=$?
      fi
      if [ "$st" -ne 0 ]; then
        echo "FAIL composer $mode: $(head -3 "$cw/$mode.err")"
        fail=1
        continue
      fi
      if ! grep -q "skipped $cw/app/vendor/phpfe-test/greet/build.php: refused" "$cw/$mode.err" ||
        ! grep -q "skipped $cw/app/vendor/phpfe-test/greet/src/bootstrap85.php: syntax error" "$cw/$mode.err" ||
        grep -q -e '/tests/' -e '/\.phpstan/' "$cw/$mode.err"; then
        echo "FAIL composer $mode: the packages' other files: $(head -3 "$cw/$mode.err")"
        fail=1
      fi
      nc=$((nc + 1))
      (cd "$cw/app" && "$cw/prog_$mode" > "$cw/$mode.got" 2> /dev/null); gs=$?
      (cd "$cw/app" && ref bin/app > "$cw/$mode.want" 2> /dev/null); ws=$?
      if [ "$gs" -ne "$ws" ] || ! cmp -s "$cw/$mode.want" "$cw/$mode.got"; then
        echo "FAIL composer $mode: status $gs (php $ws)"
        diff -a "$cw/$mode.want" "$cw/$mode.got" | head -10
        fail=1
      fi
    done
  fi
  # the program run where the project was moved (PHPFE_ROOT), its paths still the build's; without PHPFE_ROOT a note
  # names the build's root
  if [ -x "$cw/prog_authoritative" ] && mv "$cw/app" "$cw/moved"; then
    (cd "$cw/moved" && PHPFE_ROOT="$cw/moved" "$cw/prog_authoritative" > "$cw/moved.got" 2> /dev/null); gs=$?
    (cd "$cw/moved" && "$cw/prog_authoritative" > /dev/null 2> "$cw/moved.err")
    mv "$cw/moved" "$cw/app"
    if [ "$gs" -ne 0 ] || ! cmp -s "$cw/authoritative.want" "$cw/moved.got"; then
      echo "FAIL composer moved: status $gs"
      diff -a "$cw/authoritative.want" "$cw/moved.got" | head -10
      fail=1
    elif ! grep -q "PHPFE_ROOT set to the new place of $cw/app\$" "$cw/moved.err"; then
      echo "FAIL composer moved: no note without PHPFE_ROOT: $(head -2 "$cw/moved.err")"
      fail=1
    fi
    nc=$((nc + 1))
  fi
  # the same project as Composer lays it out otherwise: the path repositories inside the project and linked, not
  # copied (their real paths are not under vendor/, nor their tests the project's), vendor-dir lib/deps, and the APCu
  # autoloader (which, without apcu, behaves as the plain one)
  lw=$cw/linked
  mkdir -p "$lw"
  cp -r "$dir/composer/app/." "$lw/"
  cp -r "$dir/composer/packages" "$lw/packages"
  sed -i 's|"\.\./packages/\*", "options": {"symlink": false}|"packages/*", "options": {"symlink": true}|; s|"bin": \[|"config": {"vendor-dir": "lib/deps"},\n    "bin": [|' "$lw/composer.json"
  sed -i "s|/../vendor/autoload.php|/../lib/deps/autoload.php|" "$lw/bin/app"
  if ! (cd "$lw" && COMPOSER_HOME=$cw/home composer install --no-interaction --quiet --no-plugins --apcu-autoloader) > "$cw/linked-install.log" 2>&1 ||
    ! [ -L "$lw/lib/deps/phpfe-test/greet" ]; then
    echo "FAIL composer linked: install: $(head -3 "$cw/linked-install.log")"
    fail=1
  elif "$php" "$root/tools/phpfe/composer_files.php" "$lw" | grep -q -e '/tests/' -e "$lw/lib/deps/phpfe-test"; then
    echo "FAIL composer linked: files: $("$php" "$root/tools/phpfe/composer_files.php" "$lw" | grep -e '/tests/' -e "$lw/lib/deps/phpfe-test" | head -3)"
    fail=1
  elif ! "$root/scripts/php-build.sh" --composer "$lw" -o "$cw/prog_linked" 2> "$cw/linked.err"; then
    echo "FAIL composer linked: $(grep -v skipped "$cw/linked.err" | head -3)"
    fail=1
  else
    (cd "$lw" && "$cw/prog_linked" > "$cw/linked.got" 2> /dev/null); gs=$?
    (cd "$lw" && ref bin/app > "$cw/linked.want" 2> /dev/null); ws=$?
    if [ "$gs" -ne "$ws" ] || ! cmp -s "$cw/linked.want" "$cw/linked.got"; then
      echo "FAIL composer linked: status $gs (php $ws)"
      diff -a "$cw/linked.want" "$cw/linked.got" | head -10
      fail=1
    fi
  fi
  nc=$((nc + 1))
  # a project without vendor/autoload.php is refused with the advice to install it
  mkdir -p "$cw/bare"
  echo '{"bin": ["main.php"]}' > "$cw/bare/composer.json"
  "$root/scripts/php-build.sh" --composer "$cw/bare" -o "$cw/bare/prog" 2> "$cw/bare.err"; st=$?
  { [ "$st" -eq 1 ] && grep -q 'run composer install' "$cw/bare.err"; } ||
    { echo "FAIL composer: a project not installed: status $st: $(head -2 "$cw/bare.err")"; fail=1; }
  nc=$((nc + 1))
else
  echo "phpfe: composer/ skipped (no composer)"
fi

# serve/: the program built from it answers HTTP (prog --serve) as php -S does (serve_check.sh).
ns=0
if command -v curl > /dev/null; then
  if ! "$root/scripts/php-build.sh" "$dir/serve/index.php" --root "$dir/serve" -o "$work/serve" 2> "$work/serve.err"; then
    echo "FAIL serve: $(head -3 "$work/serve.err")"
    fail=1
  elif ! ns=$("$dir/serve_check.sh" "$work/serve" "$work" "$php" -n $exts -d error_reporting=22527 -d display_errors=0 \
    -d log_errors=1); then
    echo "$ns"
    ns=0
    fail=1
  fi
fi

nr=0
for f in "$dir"/rterr/*.php; do
  base=rterr_$(basename "$f" .php)
  if ! "$root/scripts/php-build.sh" "$f" -o "$work/$base" 2> "$work/$base.err"; then
    echo "FAIL $base: $(head -3 "$work/$base.err")"
    fail=1
    continue
  fi
  nr=$((nr + 1))
  "$work/$base" > "$work/$base.got" 2> "$work/$base.gerr"; gs=$?
  ref "$f" > "$work/$base.want" 2> "$work/$base.werr"; ws=$?
  # The whole first line, the file and line php names included.
  want=$(grep -m1 '^PHP Fatal error' "$work/$base.werr")
  got=$(grep -m1 '^PHP Fatal error' "$work/$base.gerr")
  if [ "$gs" -ne "$ws" ] || [ "$want" != "$got" ] || ! cmp -s "$work/$base.want" "$work/$base.got"; then
    echo "FAIL $base: status $gs (php $ws), [$got] (php [$want])"
    fail=1
  fi
done

nf=0
for f in "$dir"/refused/*.php; do
  base=refused_$(basename "$f" .php)
  "$root/scripts/php-build.sh" --emit-ir "$f" > "$work/$base.ir" 2> "$work/$base.err"; st=$?
  nf=$((nf + 1))
  if [ "$st" -ne 3 ] || ! grep -q '^refused: ' "$work/$base.err" || [ -s "$work/$base.ir" ]; then
    echo "FAIL $base: expected a refusal (exit 3), got exit $st: $(head -2 "$work/$base.err")"
    fail=1
  fi
done

# typeerr/: the static check of --php-strict-types finds what each file marks, and nothing in the programs that run.
nt=0
"$root/scripts/php-build.sh" --php-strict-types --emit-ir "$dir/run/arith.php" > /dev/null 2> "$work/check.err" ||
  { echo "FAIL php_check: $(head -3 "$work/check.err")"; fail=1; }
check=$root/build/phpfe/php_check
for f in "$dir"/typeerr/*.php; do
  nt=$((nt + 1))
  grep -n '// error: ' "$f" | sed -E 's|^([0-9]+):.*// error: (.*)$|\1: \2|' > "$work/typeerr.want"
  "$check" "$f" 2>&1 | sed -E 's|^[^:]*:([0-9]+): type error: |\1: |' > "$work/typeerr.got"
  if ! cmp -s "$work/typeerr.want" "$work/typeerr.got"; then
    echo "FAIL typeerr $(basename "$f"):"
    diff "$work/typeerr.want" "$work/typeerr.got" | head -10
    fail=1
  fi
done
for f in "$dir"/run/*.php; do
  nt=$((nt + 1))
  "$check" "$f" 2> "$work/check.err" || { echo "FAIL php_check $(basename "$f"): $(head -3 "$work/check.err")"; fail=1; }
done
for d in "$dir"/progs/*/; do
  nt=$((nt + 1))
  { echo "$d/main.php"; find "$d" -name '*.php' ! -name main.php | sort; } > "$work/check.list"
  "$check" --files "$work/check.list" 2> "$work/check.err" || { echo "FAIL php_check $d: $(head -3 "$work/check.err")"; fail=1; }
done
# a vendor/ directory declares for the others and is checked only with --vendor; a build with a type error fails (4)
mkdir -p "$work/tv/vendor/pkg"
printf '<?php\nfunction lib(int $n): int { return $n; }\nstrlen([]);\n' > "$work/tv/vendor/pkg/lib.php"
printf '<?php\nlib(1);\n' > "$work/tv/main.php"
"$check" "$work/tv/main.php" "$work/tv/vendor/pkg/lib.php" 2> /dev/null || { echo "FAIL php_check: vendor/ checked"; fail=1; }
"$check" --vendor "$work/tv/main.php" "$work/tv/vendor/pkg/lib.php" 2> /dev/null; st=$?
[ "$st" -eq 4 ] || { echo "FAIL php_check --vendor: status $st"; fail=1; }
printf '<?php\nlib([]);\n' > "$work/tv/main.php"
"$root/scripts/php-build.sh" --php-strict-types "$work/tv/main.php" --root "$work/tv/vendor" -o "$work/tv/prog" 2> "$work/check.err"; st=$?
{ [ "$st" -eq 4 ] && grep -q 'type error: lib(): Argument #1 (\$n) must be of type int, array given' "$work/check.err"; } ||
  { echo "FAIL php-build --php-strict-types: status $st: $(head -2 "$work/check.err")"; fail=1; }
nt=$((nt + 3))

# Every builtin the front end knows is a function of the reference (with its usual extensions: -n loses ctype and
# mbstring, which are shared modules); the runtime's own (__phprt_*, for runtime/reflection.php) are not php's.
names=$(sed -n 's/^BUILTIN([A-Z_]*, "\([a-z0-9_]*\)".*/\1/p' "$root/tools/phpfe/php_builtins.inc" | grep -v '^__phprt_')
for name in $names; do
  if [ "$("$php" -r "echo function_exists('$name') ? 1 : 0;")" != 1 ]; then
    echo "FAIL builtin $name is not a function of $php"
    fail=1
  fi
done

# The driver's .php route (scripts/nfcxx-php.rb): ./nfcxx builds and runs a program, prints the IR, and refuses the options and
# input mixes it does not take (status 2) and a construct outside the subset (status 3).
nd=0
drv() { nd=$((nd + 1)); }
if ! (cd "$work" && "$root/nfcxx" -O2 "$dir/run/control.php" -o drv_control) 2> "$work/drv.err"; then
  echo "FAIL driver: nfcxx prog.php -o prog: $(head -3 "$work/drv.err")"; fail=1
elif [ "$("$work/drv_control")" != "$(ref "$dir/run/control.php" 2> /dev/null)" ]; then
  echo "FAIL driver: the program nfcxx built prints differently from php"; fail=1
fi
drv
(cd "$work" && "$root/nfcxx" "$dir/run/arith.php") && [ -x "$work/a.out" ] || { echo "FAIL driver: no a.out without -o"; fail=1; }
drv
# tools/qbe-as assembles where it can (cc then links only), and NFCXX_PATHB_AS=gas has cc assemble the same object
case "$(uname -sm)" in "Linux x86_64" | "Linux aarch64")
  mkdir -p "$work/shim"
  printf '#!/bin/sh\ncase " $* " in *" assembler "*) echo as >> "%s";; esac\nexec "%s" "$@"\n' "$work/as.log" "$(command -v cc)" > "$work/shim/cc"
  chmod +x "$work/shim/cc"
  PATH="$work/shim:$PATH" NFCXX_PATHB_AS= "$root/scripts/php-build.sh" "$dir/run/arith.php" --keep "$work/as1" -o "$work/as1.out" && [ ! -e "$work/as.log" ] ||
    { echo "FAIL assembler: cc assembles by default"; fail=1; }
  PATH="$work/shim:$PATH" NFCXX_PATHB_AS=gas "$root/scripts/php-build.sh" "$dir/run/arith.php" --keep "$work/as2" -o "$work/as2.out" && [ -e "$work/as.log" ] ||
    { echo "FAIL assembler: NFCXX_PATHB_AS=gas"; fail=1; }
  cmp <(objdump -srd "$work/as1/0.o" | tail -n +3) <(objdump -srd "$work/as2/0.o" | tail -n +3) || { echo "FAIL assembler: the objects differ"; fail=1; }
  drv ;;
esac
"$root/nfcxx" --emit-ir "$dir/run/arith.php" | grep -q '^(producer "php")$' || { echo "FAIL driver: --emit-ir"; fail=1; }
drv
for bad in "-c" "-shared" "-S"; do
  "$root/nfcxx" $bad "$dir/run/arith.php" -o "$work/bad" 2> /dev/null; st=$?
  [ "$st" -eq 2 ] || { echo "FAIL driver: $bad with a .php input: status $st, expected 2"; fail=1; }
  drv
done
"$root/nfcxx" "$dir/run/arith.php" "$dir/run/logic.php" -o "$work/bad" 2> /dev/null; st=$?
[ "$st" -eq 2 ] || { echo "FAIL driver: two .php inputs: status $st, expected 2"; fail=1; }
drv
"$root/nfcxx" "$dir/refused/break_outside.php" -o "$work/bad" 2> "$work/drv.err"; st=$?
{ [ "$st" -eq 3 ] && grep -q '^refused: ' "$work/drv.err"; } || { echo "FAIL driver: a refused construct: status $st"; fail=1; }
drv
if ! (cd "$work" && "$root/nfcxx" --php-strict-types "$dir/run/control.php" -o drv_strict) 2> "$work/drv.err"; then
  echo "FAIL driver: --php-strict-types: $(head -3 "$work/drv.err")"; fail=1
fi
drv
"$root/nfcxx" --php-strict-types "$dir/typeerr/classes.php" -o "$work/bad" 2> /dev/null; st=$?
[ "$st" -eq 4 ] || { echo "FAIL driver: --php-strict-types with type errors: status $st, expected 4"; fail=1; }
drv

if [ "$fail" -ne 0 ]; then
  echo "phpfe: FAILED"
  exit 1
fi
echo "phpfe: $n programs print what php prints ($nu with --unbox), $nc Composer project checks, $ns HTTP requests answer as php -S does, $nr runtime errors match, $nf refusals, $nt type checks, $nd driver checks"
