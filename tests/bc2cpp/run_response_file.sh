#!/usr/bin/env bash
# bc2cpp world: scripts/response-file.rb, the Ruby port of nfcc's @file expansion, compiled by mrbbc as a closed world
# (bc2cpp/tools/script_world/). For each case of tests/nfcc/response/, stdout, stderr and exit status must be
# byte-identical to CRuby on the same script.
cd "$(dirname "$0")/../.."
root=$PWD
ruby_bin=${BC2CPP_RUBY:-ruby}
command -v "$ruby_bin" >/dev/null || { echo "SKIP bc2cpp response-file: no $ruby_bin"; exit 0; }
"$ruby_bin" -e 'exit Gem::Version.new(RUBY_VERSION) >= Gem::Version.new("4.0")' ||
  { echo "SKIP bc2cpp response-file: needs Ruby 4.0, have $("$ruby_bin" -e 'print RUBY_VERSION')"; exit 0; }
corpus=tests/nfcc/response
mkdir -p build/bc2cpp
cases=build/bc2cpp/response_file.cases
{
  for f in $(ls "$corpus" | LC_ALL=C sort); do
    echo "@$corpus/$f"
  done
  echo "-c x.c @$corpus/ws.rsp -o @$corpus/quotes.rsp @$corpus/backslash.rsp @$corpus/crlf.rsp @$corpus/empty.rsp @$corpus/emptyquotes.rsp @$corpus/nest1.rsp @$corpus/unterm.rsp @$corpus/tailbs.rsp @$corpus/utf8.rsp @$corpus/dbl.rsp @$corpus/nope.rsp @$corpus/dir.rsp '' @ -x"
  echo "@$corpus/loop.rsp"
} > "$cases"
"$ruby_bin" "$root/bc2cpp/tools/script_world/compiled_run.rb" --script scripts/response-file.rb \
  --tail 'rc = main(ARGV)\nexit(rc) if rc != 0\n' --entry 'main(ARGV)' --cases "$cases" \
  --bench "@$corpus/ws.rsp" --repeat 1 --chdir "$root" || { echo "FAIL mrbbc response_file: the cases differ"; exit 1; }
echo "PASS mrbbc response_file"
