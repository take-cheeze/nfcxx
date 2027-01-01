# frozen_string_literal: true
# The mrbbc IR inputs of the pathb_c_emit world (tests/bc2cpp/run_pathb_c_emit.sh): scripts/pathb-c-emit.rb takes only the IR
# that tools/mrbbc's lowering writes, which no corpus in the tree holds, so they are lowered here from the programs of the
# lowering suite (tests/mrbbc/lower/*.rb, mrbc_rb then build/mrbbc/mrbbc_lower) and from whole scripts (bc2cpp's mrbbc
# backend, ScriptWorldMrbbcBuild.lower_ir): the LP64 layout, and the ILP32 one (--value=4 --pointer=4 --no-ic --sym-ids, the Wio
# firmware's forms) for some. Plus two malformed IRs (the emitter's exit 1). Prints the IR paths, one a line.
#   ruby tests/bc2cpp/pathb_c_emit_irs.rb OUT_DIR
require 'fileutils'
require 'open3'
require_relative '../../bc2cpp/tools/script_world/mrbbc_build'
require_relative '../../bc2cpp/tools/script_world/reference_ruby'
require_relative 'mrbbc_harness'

root = File.expand_path('../..', __dir__)
out = File.expand_path(ARGV.fetch(0))
FileUtils.mkdir_p(out)
lower = ScriptWorldMrbbcBuild.ensure_lower
env, ruby = ScriptWorldReferenceRuby.command
mrbc = File.join(root, 'bc2cpp/tools/mrbc_rb/bin/mrbc_rb')

run = lambda do |*cmd, to:|
  o, e, st = Open3.capture3(env, *cmd)
  abort "pathb_c_emit_irs: #{cmd.join(' ')} failed: #{e}" unless st.success?
  File.binwrite(to, o) if to
end

# every 8th program of the lowering suite (sorted), and every 24th also for ILP32; then whole scripts as their native builds
# are lowered: the emitter itself (the benchmark) and the QBE emitter. Each on its own thread (MrbbcHarness.map: the work
# is processes), the IR paths in this order.
# A program that stores a byte of a word, which is an int on ILP32, is there for both layouts too.
BYTE_STORES = %w[core_first_escape].freeze
programs = Dir[File.join(root, 'tests/mrbbc/lower/*.rb')].sort.each_with_index.select do |rb, i|
  (i % 8).zero? || BYTE_STORES.include?(File.basename(rb, '.rb'))
end
jobs = programs + %w[pathb-c-emit pathb-qbe-emit].map { |name| [name, nil] }
paths = MrbbcHarness.map(jobs) do |rb, i|
  if i.nil?
    ir = File.join(out, "#{rb}.ir")
    Dir.mktmpdir('pathb-c-emit-irs') do |dir|
      File.binwrite(ir, ScriptWorldMrbbcBuild.lower_ir(sources: [File.join(root, "scripts/#{rb}.rb")], dir: dir, lower: lower))
    end
    next [ir]
  end
  base = File.join(out, File.basename(rb, '.rb'))
  run.call(*ruby, mrbc, '-o', "#{base}.rite", rb, to: nil)
  # (a program that defines a core method again asks for it in its NAME.flags; the closed world refuses it otherwise)
  flags_file = rb.sub(/\.rb\z/, '.flags')
  redef = File.file?(flags_file) ? File.read(flags_file).split.grep('--allow-core-redef') : []
  run.call(lower, '--value=8', '--pointer=8', *redef, "#{base}.rite", to: "#{base}.ir")
  next ["#{base}.ir"] unless (i % 24).zero? || BYTE_STORES.include?(File.basename(rb, '.rb'))

  run.call(lower, '--value=4', '--pointer=4', '--no-ic', '--sym-ids', *redef, "#{base}.rite", to: "#{base}.p4.ir")
  # (the world compares a refusal with CRuby's refusal, so it is caught here)
  run.call(*ruby, File.join(root, 'scripts/pathb-c-emit.rb'), "#{base}.p4.ir", to: "#{base}.p4.c")
  ["#{base}.ir", "#{base}.p4.ir"]
end.flatten
# malformed text: an unclosed form, and a stray closing parenthesis
File.write(File.join(out, 'bad_unclosed.ir'), "(module \"x\"\n  (function \"f\" (void) ()\n")
File.write(File.join(out, 'bad_close.ir'), ")\n")
paths << File.join(out, 'bad_unclosed.ir') << File.join(out, 'bad_close.ir')
puts paths.map { |p| p.delete_prefix("#{root}/") }
