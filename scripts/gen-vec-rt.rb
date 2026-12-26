#!/usr/bin/env ruby
# frozen_string_literal: true

# Writes be/nfcxx_vec_rt.h, the IR of the routines of be/nfcxx_vec_rt.cpp as C strings, with the front end that is built
# (scripts/setup-pathb.sh). --check: compares instead (tests/driver-vec-loops/run.sh).
require "open3"

ROOT = File.expand_path("..", __dir__)
OUT = "#{ROOT}/be/nfcxx_vec_rt.h"
ir, status = Open3.capture2("ruby", "#{ROOT}/scripts/pathb-dump.rb", "--ir", "--no_exceptions", "#{ROOT}/be/nfcxx_vec_rt.cpp")
exit 1 unless status.success?
text = +"/* Written by scripts/gen-vec-rt.rb from be/nfcxx_vec_rt.cpp: do not edit. The IR is that of a target of 8-byte pointers and longs. */\n" \
        "static const struct { const char *name, *ir; } ir_vec_rt[] = {\n"
functions = ir.split(/^(?=\(function )/).drop(1).map(&:strip)
functions.each do |f|
  name = f[/"([^"]+)"/, 1]
  # local to each unit that has one (it was inline, so weak, for its name)
  f = f.lines.reject { |l| l.strip == "(used)" }.join.sub("(weak)", "(static)")
  text << "  { \"#{name}\",\n"
  f.each_line(chomp: true) { |l| text << "    \"#{l.gsub("\\") { "\\\\" }.gsub('"', '\\"')}\\n\"\n" }
  text << "  },\n"
end
text << "};\n"
if ARGV == ["--check"]
  exit(File.read(OUT) == text ? 0 : 1)
else
  File.write(OUT, text)
end
