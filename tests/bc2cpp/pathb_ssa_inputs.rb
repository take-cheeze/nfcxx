# frozen_string_literal: true
# The SSA inputs of the Path B native worlds (run_pathb_ssa_qbe.sh, run_pathb_egraph.sh, run_pathb_ssa_structurize.sh), made
# by the unmodified Ruby tools under CRuby, one tool run per input, on every core (MrbbcHarness.map) and with
# reference_ruby.rb's fast start (no Bundler re-resolve per run). The files are those of the worlds' former one-at-a-time
# shell loops, byte for byte.
#
#   ruby tests/bc2cpp/pathb_ssa_inputs.rb convert OUT_DIR [--opt-under BYTES] IR...
#     OUT_DIR/<base>.ssa: scripts/pathb-ssa.rb IR's stdout, none when it fails (it refuses some inputs). Of two IRs with one
#     base name the later is kept. --opt-under: also OUT_DIR/<base>.opt.ssa, scripts/pathb-egraph.rb's stdout on each .ssa
#     under BYTES, whatever its status
#   ruby tests/bc2cpp/pathb_ssa_inputs.rb accepts SCRIPT FILE...
#     prints FILE when `ruby SCRIPT FILE` exits 0 and !FILE otherwise, in the order given
require 'fileutils'
require_relative 'mrbbc_harness'

ROOT = File.expand_path('../..', __dir__)

# CRuby on a tool, without YJIT like the reference runs: faster here too (convert and probe ~23 s -> ~15 s locally)
def tool(script, *args)
  env, ruby = ScriptWorldReferenceRuby.command(yjit: false)
  Open3.capture3(env, *ruby, File.join(ROOT, 'scripts', script), *args, chdir: ROOT, binmode: true)
end

case ARGV.shift
when 'convert'
  out = ARGV.shift or abort 'usage: pathb_ssa_inputs.rb convert OUT_DIR [--opt-under BYTES] IR...'
  opt_under = (Integer(ARGV.delete_at(ARGV.index('--opt-under') + 1)).tap { ARGV.delete('--opt-under') } if ARGV.include?('--opt-under'))
  FileUtils.mkdir_p(out)
  irs = ARGV.to_h { |ir| [File.basename(ir, '.ir'), ir] }
  MrbbcHarness.map(irs) do |base, ir|
    ssa, _, status = tool('pathb-ssa.rb', ir)
    next unless status.success?

    path = File.join(out, "#{base}.ssa")
    File.binwrite(path, ssa)
    File.binwrite(File.join(out, "#{base}.opt.ssa"), tool('pathb-egraph.rb', path).first) if opt_under && ssa.bytesize < opt_under
  end
when 'accepts'
  script = ARGV.shift or abort 'usage: pathb_ssa_inputs.rb accepts SCRIPT FILE...'
  MrbbcHarness.map(ARGV) { |file| tool(script, file)[2].success? }.zip(ARGV).each { |ok, file| puts ok ? file : "!#{file}" }
else
  abort 'usage: pathb_ssa_inputs.rb convert|accepts ...'
end
