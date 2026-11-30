#!/usr/bin/env bash
# Native mrbbc script world: all cases must match the Ruby CLI, including stderr and process status.
set -euo pipefail
cd "$(dirname "$0")/../.."
root=$PWD
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
ruby_bin=${BC2CPP_RUBY:-ruby}
"$ruby_bin" - "$work" <<'RUBY'
require 'base64'
require 'json'
work = ARGV.fetch(0)
sep = "\x1e"
cases = [["only"], [sep, sep], ["only", sep], ["tmp", "a", sep, "tmp", sep],
         ["root", "/r/x y", sep, "tmp", "", sep, "inputs", "a.cu", "b.cu", sep, "literal", "$HOME=1"],
         ["", "", sep, "line\nbreak", "\xff\xfe".b, sep, "trailing"],
         ["many", *Array.new(512) { |i| "value #{i}\n" }, sep]]
File.open(File.join(work, 'cases'), 'wb') do |file|
  file.puts JSON.generate([])
  cases.each { |args| file.puts JSON.generate(args.map { |arg| Base64.strict_encode64(arg) }) }
end
RUBY
"$ruby_bin" bc2cpp/tools/script_world/compiled_run.rb --backend mrbbc \
  --script scripts/nfcxx-state-records-main.rb --reference-script scripts/nfcxx-state-records.rb \
  --source scripts/nfcxx-state.rb --tail '$stdout.write(state.records)\n' --entry '$stdout.write(state.records); 0' \
  --cases-format base64-json --cases "$work/cases" --bench 'root /tmp inputs a.cpp' --repeat "${PATHB_BENCH_REPEAT:-3}" --chdir "$root"
echo 'PASS mrbbc nfcxx_state_records'
