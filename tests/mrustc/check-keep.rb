#!/usr/bin/env ruby
# frozen_string_literal: true
# pathb-ssa-build --keep=FILE, as scripts/pathb-ssa-apart.rb uses it: the names come after the IR, when the helper has
# already converted what is live without them and the largest functions. What it writes must not show that: a function is
# there when a name keeps it, or a function that is kept calls it, and at no other time. Both helpers, Ruby's and the
# compiled one.
require "tmpdir"
root = File.expand_path("../..", __dir__)

def function(name, linkage, callee, adds)
  steps = (1..adds).map { |i| "  (let %#{i} int (wadd int %#{i - 1} (const int #{i})))" }
  <<~IR
    (function "#{name}"
      (ret int)
      (params (param %0 "arg0" int))#{linkage && "\n  (#{linkage})"}
    #{steps.join("\n")}
      (let %#{adds + 1} int #{callee ? "(call int &\"#{callee}\" %#{adds})" : "(wadd int %#{adds} (const int 1))"})
      (return %#{adds + 1})
    )
  IR
end
IR = <<~HEAD + [
  (ir-module "keep.mir" (layout (short 2) (int 4) (long 8) (long_long 8) (pointer 8) (float 4) (double 8) (long_double 16)))
HEAD
  function("small", "weak", "leaf", 1), function("large", "weak", "called", 80), function("called", "weak", nil, 1),
  function("leaf", "weak", nil, 2), function("dead", "weak", "leaf", 2), function("linked", nil, "own", 1),
  function("own", "static", nil, 3)
].join

# the names to keep => the functions that are written, in the module's order
CASES = {
  [] => %w[linked own],
  %w[large] => %w[large called linked own],                  # (the guess was right)
  %w[small] => %w[small leaf linked own],                    # (it was not)
  %w[called] => %w[called linked own],                       # (converted because of the guess, and wanted without it)
  %w[small large dead] => %w[small large called leaf dead linked own],
  %w[absent linked] => %w[linked own],
}.freeze

def run(helper, dir, names, late)
  out = File.join(dir, "out.s")
  names_in, names_out = IO.pipe
  ir_in, ir_out = IO.pipe
  pid = spawn(*helper, "--keep=/dev/fd/3", "-o", out, "/dev/stdin", 3 => names_in, in: ir_in)
  [names_in, ir_in].each(&:close)
  send_names = -> { names_out.write(names.map { |name| "#{name}\n" }.join); names_out.close }
  send_names.call unless late
  ir_out.write(IR)
  ir_out.close
  if late
    sleep 0.3
    send_names.call
  end
  abort "#{helper.last}: failed for #{names}" unless Process.wait2(pid)[1].success?
  File.read(out)
end

helpers = [["ruby", "#{root}/scripts/pathb-ssa-build"]]
compiled = "#{root}/build/mrbbc-scripts/pathb-ssa-build"
helpers << [compiled] if system("bash", "-c", '. "$0/scripts/nfcxx-mrbbc-fresh.sh" && nfcxx_mrbbc_fresh "$0" "$1"', root, compiled)
Dir.mktmpdir do |dir|
  CASES.each do |names, want|
    texts = helpers.flat_map { |helper| [false, true].map { |late| run(helper, dir, names, late) } }
    abort "keep #{names}: the assembly depends on when the names come, or on the helper" unless texts.uniq.size == 1
    got = texts[0].scan(%r{^/\* end function (\S+) \*/$}).flatten
    abort "keep #{names}: #{got} written, not #{want}" unless got == want
  end
end
puts "keep: #{CASES.size} lists of names, #{helpers.size} helpers"
