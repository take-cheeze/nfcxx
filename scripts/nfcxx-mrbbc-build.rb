# frozen_string_literal: true
# Building a Ruby program into a native executable through mrbbc -> Path B -> tools/pathb-cg (ScriptWorldMrbbcBuild) and writing its
# stamp (scripts/nfcxx-mrbbc.rb: the build's inputs and their digest). Shared by scripts/setup-mrbbc-scripts.rb (the driver's
# helpers) and scripts/mrbbc-run.rb (any script, cached). Needs bc2cpp's gems (the Gemfile's prism): run under bundle exec.
require 'open3'
require 'rbconfig'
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

  # The settings of HELPER, [MRBBC_VALUE, RT_CFLAGS]: its gc_growth, gc_first, gc_max, map_reads and small_values. Only x86-64 Linux has 4-byte values among the
  # 64-bit hosts. MRBBC_VALUE and RT_CFLAGS win.
  def runtime(helper)
    host = RbConfig::CONFIG.values_at('host_os', 'host_cpu')
    linux64 = host[0].start_with?('linux') && %w[x86_64 amd64].include?(host[1])
    # (worker threads: the 8-byte layout's collector on Linux, mrbrt.c's WORKERS_ON)
    threads = helper.threads && linux64 && ENV['NFCXX_MRBBC_THREADS'] != '0'
    small = helper.small_values && linux64 && !threads
    growth = helper.gc_growth ? "-DMRBBC_GC_GROWTH_PERCENT=#{helper.gc_growth} " : ''
    first = helper.gc_first ? "-DMRBBC_GC_MIN_THRESHOLD=#{helper.gc_first << 20} " : ''
    max = helper.gc_max ? "-DMRBBC_GC_MAX_THRESHOLD=#{helper.gc_max << 20} " : ''
    maps = helper.map_reads ? '-DMRBBC_MAP_READS=1 ' : ''
    value = ENV.fetch('MRBBC_VALUE', small ? '4' : '8')
    workers = threads?(helper, value) ? '-DMRBBC_THREADS=1 -pthread ' : ''
    [value, "#{growth}#{first}#{max}#{maps}#{workers}#{ENV.fetch('RT_CFLAGS', '')}".strip]
  end

  # Whether HELPER is built on the runtime with worker threads (its threads: true): Linux with 8-byte values, where they are
  # tested (docs/notes/mrbbc-thread-ractor.md). NFCXX_MRBBC_THREADS=0 turns them off.
  def threads?(helper, value = runtime(helper)[0])
    helper.threads && value == '8' && RbConfig::CONFIG['host_os'].start_with?('linux') && ENV['NFCXX_MRBBC_THREADS'] != '0'
  end

  # The core constants a helper reads once at its start (`x.is_a?(Array)`, `when String`), not at each use. No helper assigns one.
  CORE_CONSTS = File.join(ROOT, 'scripts/nfcxx-mrbbc-core-consts.txt')

  # [MRBBC_VALUE, RT_CFLAGS] of a build that is no helper's
  def defaults = [ENV.fetch('MRBBC_VALUE', '8'), ENV.fetch('RT_CFLAGS', '')]

  # what a build depends on besides its input files: WHAT (lines naming the program) and the toolchain's settings (RUNTIME:
  # runtime's or defaults')
  def settings(what, runtime: defaults)
    [*what, "value #{runtime[0]}", "cc #{cc}", "cc-version #{cc_version}", "rt-cflags #{runtime[1]}",
     "codegen #{NfcxxMrbbc.stamp_name(ScriptWorldMrbbcBuild.codegen_exe)}",
     "lower #{NfcxxMrbbc.stamp_name(ScriptWorldMrbbcBuild.lower)}", "naraku #{ENV.fetch('MRBBC_NARAKU_DIR', '')}",
     *(ScriptWorldMrbbcBuild.backend == 'c' ? ["backend c #{ENV.fetch('MRBBC_C_CFLAGS', '-O2')}"] : [])]
  end

  # the stamp's inputs out of PATHS: files of the repository (gems installed under it excluded: Gemfile.lock stands for them),
  # the code generator and lowerer executables wherever they are, and KEEP (absolute paths kept as they are: a script outside the repository)
  def stamp_inputs(paths, keep: [])
    tools = [ScriptWorldMrbbcBuild.codegen_exe, ScriptWorldMrbbcBuild.lower].map { |p| NfcxxMrbbc.stamp_name(p) }
    kept = keep.map { |p| NfcxxMrbbc.stamp_name(p) }
    (paths + keep).map { |p| NfcxxMrbbc.stamp_name(p) }.uniq.select do |name|
      tools.include?(name) || kept.include?(name) ||
        (!name.start_with?('/') && !name.match?(%r{\A(?:vendor|\.bundle)/|/gems/}) && File.file?(File.join(ROOT, name)))
    end
  end

  # build SOURCES (in load order) into EXE and write its stamp from SETTINGS; INPUTS are further files EXE goes stale against
  # (KEEP: those to list even outside the repository). IR_OUTPUT: where to keep the program's Path B IR, or nil. Returns EXE.
  # RUNTIME: as settings has it. CORE_CONSTS: the constants' file (CORE_CONSTS for a helper), or nil. Aborts (SystemExit) when the build fails.
  def build(exe, sources:, settings:, return_status: false, inputs: [], keep: [], ir_output: nil, runtime: defaults,
            core_consts: nil, extra_c: [], module_natives: nil, type_flow_in: nil, float_inline: true,
            threads: false)
    inputs = inputs.dup
    inputs << core_consts if core_consts
    built = ScriptWorldMrbbcBuild.build(sources: sources, output: exe, return_status: return_status, inputs: inputs,
                                        ir_output: ir_output, value: runtime[0], rt_cflags: runtime[1],
                                        closed_native: core_consts, extra_c: extra_c, module_natives: module_natives,
                                        type_flow_in: type_flow_in, float_inline: float_inline, threads: threads)
    inputs += $LOADED_FEATURES + NfcxxMrbbc::TOOLCHAIN_EXTRA.flat_map { |pattern| Dir.glob(pattern, base: ROOT) }
    NfcxxMrbbc.write_stamp(built, settings, stamp_inputs(inputs, keep: keep))
    built
  end
end
