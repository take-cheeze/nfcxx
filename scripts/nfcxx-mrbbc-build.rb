# frozen_string_literal: true
# Building a Ruby program into a native executable through mrbbc -> Path B -> QBE (ScriptWorldMrbbcBuild) and writing its
# stamp (scripts/nfcxx-mrbbc.rb: the build's inputs and their digest). Shared by scripts/setup-mrbbc-scripts.rb (the driver's
# helpers) and scripts/mrbbc-run.rb (any script, cached). Needs bc2cpp's gems (the Gemfile's prism): run under bundle exec.
require 'open3'
require_relative '../bc2cpp/tools/script_world/mrbbc_build'
require_relative 'nfcxx-mrbbc'

module NfcxxMrbbcBuild
  module_function

  ROOT = NfcxxMrbbc::ROOT

  def cc = ENV.fetch('CC', 'cc')

  def cc_version
    @cc_version ||= Open3.capture2e(cc, '--version')[0].lines.first.to_s.chomp
  rescue SystemCallError
    @cc_version = ''
  end

  # what a build depends on besides its input files: WHAT (lines naming the program) and the toolchain's settings
  def settings(what)
    [*what, "value #{ENV.fetch('MRBBC_VALUE', '8')}", "cc #{cc}", "cc-version #{cc_version}",
     "rt-cflags #{ENV.fetch('RT_CFLAGS', '')}", "qbe #{NfcxxMrbbc.stamp_name(ScriptWorldMrbbcBuild.qbe)}",
     "lower #{NfcxxMrbbc.stamp_name(ScriptWorldMrbbcBuild.lower)}", "onigmo #{ENV.fetch('MRBBC_ONIGMO_DIR', '')}"]
  end

  # the stamp's inputs out of PATHS: files of the repository (gems installed under it excluded: Gemfile.lock stands for them),
  # the QBE and lowerer executables wherever they are, and KEEP (absolute paths kept as they are: a script outside the repository)
  def stamp_inputs(paths, keep: [])
    tools = [ScriptWorldMrbbcBuild.qbe, ScriptWorldMrbbcBuild.lower].map { |p| NfcxxMrbbc.stamp_name(p) }
    kept = keep.map { |p| NfcxxMrbbc.stamp_name(p) }
    (paths + keep).map { |p| NfcxxMrbbc.stamp_name(p) }.uniq.select do |name|
      tools.include?(name) || kept.include?(name) ||
        (!name.start_with?('/') && !name.match?(%r{\A(?:vendor|\.bundle)/|/gems/}) && File.file?(File.join(ROOT, name)))
    end
  end

  # build SOURCES (in load order) into EXE and write its stamp from SETTINGS; INPUTS are further files EXE goes stale against
  # (KEEP: those to list even outside the repository). IR_OUTPUT: where to keep the program's Path B IR, or nil. Returns EXE.
  # Aborts (SystemExit) when the build fails.
  def build(exe, sources:, settings:, return_status: false, inputs: [], keep: [], ir_output: nil)
    inputs = inputs.dup
    built = ScriptWorldMrbbcBuild.build(sources: sources, output: exe, return_status: return_status, inputs: inputs,
                                        ir_output: ir_output)
    inputs += $LOADED_FEATURES + NfcxxMrbbc::TOOLCHAIN_EXTRA.flat_map { |pattern| Dir.glob(pattern, base: ROOT) }
    NfcxxMrbbc.write_stamp(built, settings, stamp_inputs(inputs, keep: keep))
    built
  end
end
