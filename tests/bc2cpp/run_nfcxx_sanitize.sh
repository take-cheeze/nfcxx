#!/usr/bin/env bash
# Native sanitizer-validation world: the original Ruby script remains the reference, including every error status.
set -euo pipefail
cd "$(dirname "$0")/../.."
root=$PWD
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
ruby_bin=${BC2CPP_RUBY:-ruby}
"$ruby_bin" - "$work/cases" <<'RUBY'
require 'json'
implemented = %w[undefined signed-integer-overflow integer-divide-by-zero shift bounds null unreachable return float-cast-overflow]
names = ['', *implemented, implemented.join(','), 'undefined,', ',', ',undefined', 'undefined,,bounds',
         'undefined,,', 'address', 'unknown,bounds', "bad\nname"]
# Option tokens are text: malformed UTF-8 causes CRuby encoding exceptions, outside this native world's corpus.
cases = [[], ['check'], ['check', 'undefined'], ['wrong', 'undefined', '0']]
names.each { |name| %w[0 1].each { |freestanding| cases << ['check', name, freestanding] } }
cases << ['check', 'undefined', '0', 'ignored-extra']
File.open(ARGV.fetch(0), 'wb') do |file|
  cases.each { |args| file.puts JSON.generate(args.map { |arg| [arg].pack('m0') }) }
end
RUBY
"$ruby_bin" bc2cpp/tools/script_world/compiled_run.rb --backend mrbbc \
  --script scripts/nfcxx-sanitize.rb --source scripts/nfcxx-sanitize-main.rb \
  --tail 'if $PROGRAM_NAME == __FILE__\n  cmd, sanitize, freestanding = ARGV\n  abort "nfcxx-sanitize: check SANITIZE FREESTANDING" unless cmd == "check" && freestanding\n  msg = check(sanitize, freestanding)\n  if msg\n    warn msg\n    exit 2\n  end\nend\n' \
  --entry 'nfcxx_sanitize_run(ARGV)' --cases-format base64-json --cases "$work/cases" \
  --bench 'check undefined,bounds 0' --repeat "${PATHB_BENCH_REPEAT:-3}" --chdir "$root"
echo 'PASS mrbbc nfcxx_sanitize'
