#!/usr/bin/env bash
# The CRuby layer's test: each extension under this directory (cxtest, and erb's escape: a snapshot in erb_escape/ext, or the
# directory ERB_ESCAPE_DIR names)
# is built twice from the same C source, with CRuby's mkmf and against tests/mrbbc/runtime/cruby_compat, and its program
# (app.rb) runs under CRuby and lowered by mrbbc. The two outputs must be the same.
# Needs what the mrbbc backend needs (the pinned prism gem, a C compiler, the Onigmo library) and a CRuby with its headers.
# RUBY_CMD overrides the command that runs bc2cpp (default `bundle exec ruby`); CRUBY is the CRuby that runs the expected
# side (default `ruby`). MRBBC_GC_THRESHOLD=1 collects at every allocation in the lowered run. CRUBY_COMPAT_ONLY=a,b runs
# only the tests named. The released gems of gems.txt are fetched from rubygems.org (curl) on the first run.
set -eu
here=$(cd "$(dirname "$0")" && pwd)
cx=$(cd "$here/.." && pwd)
root=$(cd "$here/../../../../.." && pwd)
rt=$root/tests/mrbbc/runtime
ruby_cmd=${RUBY_CMD:-bundle exec ruby}
cruby=${CRUBY:-ruby}
cd "$root"
scripts/setup-mrbbc.sh >/dev/null
scripts/mrbbc-codegen --check
onig_out=$("$rt/naraku.sh") || exit 1
onig_inc=$(printf '%s\n' "$onig_out" | sed -n 1p)
onig_lib=$(printf '%s\n' "$onig_out" | sed -n 2p)
work=${TMPDIR:-/tmp}/cruby-compat.$$
mkdir -p "$work"
[ -n "${KEEP:-}" ] && echo "work: $work" >&2 || trap 'rm -rf "$work"' EXIT
cflags=(-DMRBBC_VALUE=8 -DMRBBC_GC_CONSERVATIVE=1)
cc -std=gnu11 -O1 -w "${cflags[@]}" -I"$onig_inc" -c "$rt/mrbrt.c" -o "$work/mrbrt.o"
cc -std=gnu11 -O1 -Wall -Wextra -Wno-unused-parameter -Werror "${cflags[@]}" -I"$cx" -I"$onig_inc" -c "$cx/cruby_rt.c" -o "$work/cruby_rt.o"

failed=0
# write_extconf DIR FLAGS...: DIR/extconf.h, the header mkmf writes (the extension includes it), with each -D flag of FLAGS
write_extconf() {
  local dir=$1 f d n v; shift
  : > "$dir/extconf.h"
  for f in "$@"; do
    case $f in -D*)
      d=${f#-D}; n=${d%%=*}; v=${d#*=}; [ "$v" = "$d" ] && v=1
      printf '#ifndef %s\n#define %s %s\n#endif\n' "$n" "$n" "$v" >> "$dir/extconf.h" ;;
    esac
  done
}

# run_one NAME EXT_DIR APP INIT [SOURCES [CFLAGS...]]: the extension's sources are EXT_DIR/*.c (or the comma-separated
# SOURCES), compiled with CFLAGS on both sides; its Init function Init_INIT
run_one() {
  local name=$1 ext=$2 app=$3 init=$4 srcs=${5:--} w=$work/$1
  # CRUBY_COMPAT_ONLY=a,b runs only those tests
  [ -n "${CRUBY_COMPAT_ONLY:-}" ] && [[ ",$CRUBY_COMPAT_ONLY," != *",$name,"* ]] && return 0
  shift 4; [ $# -gt 0 ] && shift
  local xflags=("$@") xlibs=() files=()
  for f in "$@"; do case $f in -l*|-Wl,*) xlibs+=("$f") ;; esac; done  # link flags, on both sides
  if [ "$srcs" = - ]; then files=("$ext"/*.c); else IFS=, read -ra files <<< "$srcs"; files=("${files[@]/#/$ext/}"); fi
  # shellcheck disable=SC2206 # (a source may be a glob)
  files=(${files[@]})
  mkdir -p "$w/cruby" "$w/mrbbc"
  # the CRuby side's copies sit in $w/cruby, so an include that climbs out of the extension's directory (nio4r's
  # nio4r_ext.c includes ../libev/ev.c) resolves through the sibling directories of the extension, linked into $w
  for s in "$ext"/../*/; do [ -d "$s" ] && ln -sfn "$(cd "$s" && pwd)" "$w/$(basename "$s")"; done
  # CRuby: mkmf builds the extension (a generated extconf, never the gem's); the program runs with it required
  cp "${files[@]}" "$w/cruby/"
  cp "$ext"/*.h "$w/cruby/" 2>/dev/null || true
  # the extension's directory is on the include path too: a source that includes a sibling directory's header (json's generator)
  # CPPFLAGS too: mkmf compiles a C++ source (.cc) with CXXFLAGS and CPPFLAGS, not CFLAGS
  # a C++ source needs the C++ runtime's library (the gem's extconf has have_library('stdc++'), which is this flag)
  # its directory is an rpath too: CRuby's own loader (nix) does not search the system's libraries
  local cxxlib=""
  for c in "${files[@]}"; do case "$c" in *.cc|*.cpp) cxxlib="\$LIBS << ' -lstdc++'; \$LDFLAGS << ' -Wl,-rpath,$(dirname "$(c++ -print-file-name=libstdc++.so.6)")'" ;; esac; done
  printf "require 'mkmf'\n\$CFLAGS << ' -I%s %s'\n\$CPPFLAGS << ' -I%s'\n\$CXXFLAGS = \$CXXFLAGS.to_s + ' %s'\n%s\n\$LIBS << ' %s'\ncreate_makefile('%s')\n" "$(cd "$ext" && pwd)" "${xflags[*]}" "$(cd "$ext" && pwd)" "${xflags[*]}" "$cxxlib" "${xlibs[*]}" "$init" > "$w/cruby/extconf.rb"
  # a gem's extconf.h (mkmf's create_header: its configuration results, here the -D flags) is generated for both sides
  write_extconf "$w/cruby" "${xflags[@]}"
  # a test with a `system` file runs the CRuby side on the system's own copy of the extension (digest: its Init functions are
  # several extensions, digest, digest/md5, ...; the expected output is what CRuby's own gives)
  if [ ! -f "$(dirname "$app")/system" ]; then
    (cd "$w/cruby" && "$cruby" extconf.rb >/dev/null && make >/dev/null 2>"$w/cruby/make.log") || { cat "$w/cruby/make.log" >&2; failed=1; return 0; }
  fi
  # a test's lib/ directory (its stubs of the gem's Ruby files, empty; the layer's require is a no-op) is on CRuby's path only
  local incs=(-I"$w/cruby")
  [ -d "$(dirname "$app")/lib" ] && incs+=(-I"$(dirname "$app")/lib")
  # a test with an `inline` file (one path a line, relative to the gem's root) runs the gem's own Ruby part: CRuby loads it from the
  # gem's lib, the lowered program has those files before its app.rb (their `require` of the extension's feature loads it)
  local inline=$(dirname "$app")/inline gemroot=$ext/../.. inl_files=()
  if [ -f "$inline" ]; then
    while read -r f; do [ -n "$f" ] && inl_files+=("$gemroot/$f"); done < "$inline"
    incs+=(-I"$gemroot/lib")
  fi
  # the extension is loaded by the program's own require (feature NAME) when the test's app.rb does so, else before the program
  local preload=(-r"$init")
  grep -Eq "^require '$init(\.so)?'" "$app" "${inl_files[@]}" && preload=()
  "$cruby" "${incs[@]}" "${preload[@]}" "$app" > "$w/expected.txt" 2>&1 || true
  # mrbbc: the program lowered with the extension's method names as native ones, the extension built against the layer
  natives=$(ruby "$cx/gen_names.rb" "${files[@]}" | paste -sd, -)
  # a test's `natives` file: more names the lowering takes as dynamic sends (a gem's Ruby part calls a method of a Ruby
  # implementation that is not this one, in a branch that never runs here: bigdecimal.rb's JRuby `to_java.move_point_right`)
  [ -f "$(dirname "$app")/natives" ] && natives=$natives,$(paste -sd, "$(dirname "$app")/natives")
  # the dispatcher of the extension's calls by name (gen_send.rb) goes before the program
  $ruby_cmd "$cx/gen_send.rb" bc2cpp/tools/mrbc_rb/bin/mrbc_rb build/mrbbc/mrbbc_lower "$w/mrbbc" "${files[@]}" > "$w/mrbbc/program.rb"
  [ ${#inl_files[@]} -gt 0 ] && cat "${inl_files[@]}" >> "$w/mrbbc/program.rb"
  cat "$app" >> "$w/mrbbc/program.rb"
  # a test with an `allow_core_redef` file: its program (the gem's Ruby part, or the dispatcher) defines a core method again,
  # which the closed world refuses without --allow-core-redef (date: its app.rb's Rational stand-in)
  local redef=0
  [ -f "$(dirname "$app")/allow_core_redef" ] && redef=1
  BC2CPP_MRBBC_ALLOW_CORE_REDEF=$redef MRBBC_CLOSED_REQUIRES=1 BC2CPP_MRBBC_NATIVE=$natives OUT_DIR=$w/mrbbc OUT_SYMBOL=app $ruby_cmd bc2cpp/tools/bc2cpp/bc2cpp.rb --mrbbc-value=8 "$w/mrbbc/program.rb" > "$w/mrbbc/app.ir"
  $ruby_cmd scripts/pathb-qbe-emit.rb "$w/mrbbc/app.ir" > "$w/mrbbc/app.ssa"
  scripts/mrbbc-codegen "$w/mrbbc/app.ssa" > "$w/mrbbc/app.s"
  cc -c -x assembler "$w/mrbbc/app.s" -o "$w/mrbbc/app.o"
  local objs=() link=cc
  # a flag with a quoted string value is written \"..\" for mkmf's Makefile (the shell takes the backslashes out there); the compiler is run
  # with no shell: -DSYSCONFDIR=\"/etc\" is -DSYSCONFDIR="/etc" for it
  local lflags=("${xflags[@]//\\\"/\"}")
  write_extconf "$w/mrbbc" "${lflags[@]}"
  for c in "${files[@]}"; do
    # the extension's own warnings go to a log (shown when the compile fails); an undeclared function is an error: it is an
    # API the layer lacks (-w would hide it)
    case "$c" in
      *.cc|*.cpp)
        # a C++ source (unf_ext) is compiled by the C++ compiler and the program is linked by it (libstdc++)
        link=c++
        c++ -std=gnu++17 -O1 "${cflags[@]}" "${lflags[@]}" -I"$cx" -I"$onig_inc" -I"$ext" -I"$w/mrbbc" -c "$c" \
          -o "$w/mrbbc/$(basename "$c" | sed 's/\.[^.]*$//').o" 2>>"$w/mrbbc/cc.log" || { cat "$w/mrbbc/cc.log" >&2; failed=1; return 0; } ;;
      *)
        cc -std=gnu11 -O1 -Werror=implicit-function-declaration "${cflags[@]}" "${lflags[@]}" -I"$cx" -I"$onig_inc" -I"$ext" -I"$w/mrbbc" -c "$c" \
          -o "$w/mrbbc/$(basename "$c" .c).o" 2>>"$w/mrbbc/cc.log" || { cat "$w/mrbbc/cc.log" >&2; failed=1; return 0; } ;;
    esac
    objs+=("$w/mrbbc/$(basename "$c" | sed 's/\.[^.]*$//').o")
  done
  # the program's own require of the feature loads it (CX_FEATURES) when its app.rb requires it, else Init runs before the program
  local driver_def=("-DCX_INITS=X($init)") fmap=""
  # a test's `features` file: lines "FEATURE INIT", the extensions of the other features the program requires (digest/md5 ...)
  if [ -f "$(dirname "$app")/features" ]; then
    while read -r ft fi; do [ -n "$ft" ] && fmap="$fmap XA(\"$ft\", $fi)"; done < "$(dirname "$app")/features"
  fi
  grep -Eq "^require '$init(\.so)?'" "$app" "${inl_files[@]}" && driver_def=("-DCX_INITS=" "-DCX_FEATURES=X($init)" "-DCX_FEATURE_MAP=$fmap")
  cc -std=gnu11 -O1 -Wall -Werror "${cflags[@]}" "${driver_def[@]}" -I"$cx" -c "$cx/driver.c" -o "$w/mrbbc/driver.o"
  # a test with a `host` file needs the runtime's host layer (ENV, files): the runtime built with libuv
  local rt_obj=$work/mrbrt.o hlibs=()
  if [ -f "$(dirname "$app")/host" ]; then
    rt_obj=$work/mrbrt-host.o
    cc -std=gnu11 -O1 -w "${cflags[@]}" -DMRBBC_LIBUV=1 -I"$onig_inc" -c "$rt/mrbrt.c" -o "$rt_obj"
    cc -std=gnu11 -O1 -w "${cflags[@]}" -DMRBBC_LIBUV=1 -c "$rt/mrbrt_uv.c" -o "$work/mrbbc_uv.o"
    hlibs=("$work/mrbbc_uv.o" -luv)
  fi
  $link "$w/mrbbc/driver.o" "$w/mrbbc/app.o" "${objs[@]}" "$work/cruby_rt.o" "$rt_obj" "$onig_lib" -lm "${hlibs[@]}" "${xlibs[@]}" -o "$w/mrbbc/app"
  "$w/mrbbc/app" > "$w/out.txt" 2>&1 || true
  if diff -u "$w/expected.txt" "$w/out.txt"; then
    echo "cruby-compat $name: the lowered program with the extension matches CRuby ($(wc -l < "$w/out.txt") lines)"
  else
    echo "FAIL cruby-compat $name" >&2
    failed=1
  fi
  # again with the collector's marking on helper threads (MARK_PAR), at a threshold that collects often: the same output
  if [ -z "${MRBBC_GC_THRESHOLD:-}" ]; then
    MRBBC_GC_THREADS=2 MRBBC_GC_THRESHOLD=100000 "$w/mrbbc/app" > "$w/out_par.txt" 2>&1 || true
    if ! diff -u "$w/expected.txt" "$w/out_par.txt"; then
      echo "FAIL cruby-compat $name (MRBBC_GC_THREADS=2)" >&2
      failed=1
    fi
  fi
}

run_one cxtest "$here/cxtest" "$here/cxtest/app.rb" cxtest
run_one erb-escape "${ERB_ESCAPE_DIR:-$here/erb_escape/ext}" "$here/erb_escape/app.rb" escape
run_one idpunct "$here/idpunct" "$here/idpunct/app.rb" idpunct
run_one regmatch "$here/regmatch" "$here/regmatch/app.rb" regmatch
run_one idpunct "$here/idpunct" "$here/idpunct/app.rb" idpunct
run_one apinext "$here/apinext" "$here/apinext/app.rb" apinext

# the released gems of gems.txt: fetched once (checked by SHA-256), each test's app.rb run against its extension
gems=${CRUBY_COMPAT_GEMS:-$root/build/cruby_compat/gems}
mkdir -p "$gems"
while read -r -u 3 test gem version sum dir init srcs extra; do
  case "$test" in ''|'#'*) continue ;; esac
  [ -n "${CRUBY_COMPAT_ONLY:-}" ] && [[ ",$CRUBY_COMPAT_ONLY," != *",$test,"* ]] && continue  # no fetch either
  g=$gems/$gem-$version
  if [ ! -d "$g/ext" ]; then
    curl -fsSL --retry 3 -o "$gems/$gem-$version.gem" "https://rubygems.org/downloads/$gem-$version.gem" ||
      { echo "FAIL cruby-compat $test: fetching $gem $version failed" >&2; failed=1; continue; }
    if [ "$(sha256sum "$gems/$gem-$version.gem" | cut -d' ' -f1)" != "$sum" ]; then
      echo "FAIL cruby-compat $test: $gem-$version.gem does not match its SHA-256" >&2; failed=1; continue
    fi
    rm -rf "$g.tmp" && mkdir -p "$g.tmp" && tar -xOf "$gems/$gem-$version.gem" data.tar.gz | tar -xz -C "$g.tmp" && mv "$g.tmp" "$g"
  fi
  # a static library that a flag names in another gem beside this one (mini_racer's V8, 200 MB): run where that gem is
  lib=$(printf '%s\n' ${extra//@GEM@/$g} | sed -n 's/^-Wl,\(\/.*\.a\)$/\1/p')
  if [ -n "$lib" ] && [ ! -f "$lib" ]; then echo "cruby-compat $test: not run, there is no $lib"; continue; fi
  # shellcheck disable=SC2086
  run_one "$test" "$g/$dir" "$here/$test/app.rb" "$init" "$srcs" ${extra//@GEM@/$g}
done 3< "$here/gems.txt"
exit $failed
