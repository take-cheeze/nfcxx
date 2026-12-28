#!/usr/bin/env bash
# bc2cpp world: scripts/driver-options.rb, nfcc's option parsing (parse_wp_option so far), compiled by mrbbc as a closed
# world (bc2cpp/tools/script_world/). For each -Wp option of tests/nfcc/wp-options.txt, stdout, stderr and exit status
# must be byte-identical to CRuby on the same script.
cd "$(dirname "$0")/../.."
root=$PWD
ruby_bin=${BC2CPP_RUBY:-ruby}
command -v "$ruby_bin" >/dev/null || { echo "SKIP bc2cpp driver-options: no $ruby_bin"; exit 0; }
"$ruby_bin" -e 'exit Gem::Version.new(RUBY_VERSION) >= Gem::Version.new("4.0")' ||
  { echo "SKIP bc2cpp driver-options: needs Ruby 4.0, have $("$ruby_bin" -e 'print RUBY_VERSION')"; exit 0; }
mkdir -p build/bc2cpp
cases=build/bc2cpp/driver_options.cases
"$ruby_bin" -e 'require "shellwords"; File.readlines(ARGV[0], chomp: true).each { |l| next if l.empty? || l.start_with?("#"); puts Shellwords.escape(l) }' \
  tests/nfcc/wp-options.txt > "$cases" || { echo "FAIL mrbbc driver_options: no cases"; exit 1; }
"$ruby_bin" "$root/bc2cpp/tools/script_world/compiled_run.rb" --script scripts/driver-options.rb \
  --tail 'rc = main(ARGV)\nexit(rc) if rc != 0\n' --entry 'main(ARGV)' --cases "$cases" \
  --bench "-Wp,-MD,dep.d,-MT,tgt" --repeat 1 --chdir "$root" || { echo "FAIL mrbbc driver_options: the cases differ"; exit 1; }
echo "PASS mrbbc driver_options"
