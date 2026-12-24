#!/usr/bin/env bash
# The native mrbc_rb (docs/notes/mrbc-rb-native.md) against CRuby's: builds bc2cpp/tools/mrbc_rb as an mrbbc executable
# (bc2cpp/tools/mrbc_rb/native/build.rb) and compiles a corpus with both, `mrbc_rb -o OUT.mrb FILE.rb`; the .mrb files must be
# byte-identical, and where CRuby's refuses a file (status != 0) the native one must refuse it with the same status and
# the same reason (MRBC_RB_LOG's line). No real mrbc runs: MRBC_FALLBACK is /bin/false, so a crash of either shows.
#
#   tests/mrbc-rb-native/run.sh [FILE.rb ...]
#     The corpus defaults to tests/mrbbc/lower/*.rb and scripts/*.rb. MRBC_RB_NATIVE=PATH tests that executable instead of
#     building one. Exits 77 when a prerequisite is missing (bundler and the prism gem, QBE, libuv, a C compiler).
set -u
root=$(cd "$(dirname "$0")/../.." && pwd)
cd "$root"
skip() { echo "mrbc-rb-native: SKIP: $*"; exit 77; }
command -v bundle >/dev/null 2>&1 || skip "bundle is not installed"
bundle exec ruby -e 'require "prism"' >/dev/null 2>&1 || skip "the prism gem is not installed (bundle install)"
command -v "${CC:-cc}" >/dev/null 2>&1 || skip "no C compiler"
pkg-config --exists libuv 2>/dev/null || skip "libuv's development files are missing (libuv1-dev pkg-config)"

export MRBC_FALLBACK=/bin/false
work=$(mktemp -d "${TMPDIR:-/tmp}/mrbc-rb-native.XXXXXX")
trap 'rm -rf "$work"' EXIT

native=${MRBC_RB_NATIVE:-}
if [ -z "$native" ]; then
  [ -x "${QBE:-$(ruby scripts/pathb-cg.rb)}" ] || skip "no code generator (scripts/pathb-cg.rb)"
  native=$work/mrbc_rb
  start=$(date +%s)
  bundle exec ruby bc2cpp/tools/mrbc_rb/native/build.rb -o "$native" >/dev/null || { echo "FAIL: the native build failed" >&2; exit 1; }
  echo "built the native mrbc_rb in $(( $(date +%s) - start ))s ($(wc -c < "$native") bytes)"
fi

if [ $# -gt 0 ]; then
  files=("$@")
else
  files=(tests/mrbbc/lower/*.rb scripts/*.rb)
fi

# CRuby's outputs: one process for the whole corpus (bin/mrbc_rb once per file would spend most of the time starting Ruby)
list=$work/files
printf '%s\n' "${files[@]}" > "$list"
mkdir -p "$work/ref" "$work/nat"
bundle exec ruby -e '
  require_relative File.expand_path("bc2cpp/tools/mrbc_rb/cli", Dir.pwd)
  out_dir, list = ARGV
  File.readlines(list, chomp: true).each_with_index do |f, i|
    status = begin
      $stderr.reopen(File.join(out_dir, "#{i}.err"), "w")
      ENV["MRBC_RB_LOG"] = File.join(out_dir, "#{i}.log")
      MrbcRb::Cli.run(["-o", File.join(out_dir, "#{i}.mrb"), f])
    rescue SystemExit => e
      e.status
    end
    File.write(File.join(out_dir, "#{i}.status"), "#{status}\n")
  end
' "$work/ref" "$list" 2>/dev/null

same=0 differ=0 refused_both=0 mismatch=0
i=0
for f in "${files[@]}"; do
  MRBC_RB_LOG="$work/nat/$i.log" "$native" -o "$work/nat/$i.mrb" "$f" 2>"$work/nat/$i.err"
  nstatus=$?
  rstatus=$(cat "$work/ref/$i.status" 2>/dev/null || echo missing)
  if [ "$rstatus" = 0 ] && [ "$nstatus" = 0 ]; then
    if cmp -s "$work/ref/$i.mrb" "$work/nat/$i.mrb"; then
      same=$((same + 1))
    else
      differ=$((differ + 1))
      echo "DIFFER: $f"
    fi
  elif [ "$rstatus" = "$nstatus" ] && [ "$(cut -f1,2 "$work/ref/$i.log" 2>/dev/null)" = "$(cut -f1,2 "$work/nat/$i.log" 2>/dev/null)" ]; then
    refused_both=$((refused_both + 1))
  else
    mismatch=$((mismatch + 1))
    echo "STATUS: $f (CRuby $rstatus, native $nstatus): $(cut -f1,2 "$work/ref/$i.log" 2>/dev/null | head -c 200) / $(cut -f1,2 "$work/nat/$i.log" 2>/dev/null | head -c 300) $(head -c 300 "$work/nat/$i.err")"
  fi
  i=$((i + 1))
done
echo "mrbc-rb-native: ${#files[@]} files: $same identical, $differ different, $refused_both refused by both, $mismatch status mismatches"
[ $differ = 0 ] && [ $mismatch = 0 ]
