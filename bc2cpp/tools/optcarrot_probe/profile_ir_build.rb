# frozen_string_literal: true

require 'fileutils'
require 'open3'
require 'shellwords'

# OPTCARROT_PROFILE_IR=FILE (compiled_run.rb): the compiled gem's translation units (register.cxx, which includes shard 0,
# and the further shards) built again by `nfcxx --profile-ir` (Path B's block counters, docs/notes/profile-ir.md) and linked
# in front of the gcc-built libmruby.a, so the gem's archive members are never pulled; the rest of mruby stays gcc and counts
# nothing. The profile run writes the counts of the generated code, per function and line, in callgrind's format.
module OptcarrotProfileIr
  module_function

  # The nfcxx driver: NFCXX, else the one in the tree bc2cpp lives in (it needs a built Path B: build/edg).
  def nfcxx(tree_root)
    path = ENV['NFCXX'].to_s
    path = File.expand_path('../nfcxx', tree_root) if path.empty?
    abort "OPTCARROT_PROFILE_IR: #{path} is not an executable nfcxx (set NFCXX)" unless File.executable?(path)
    unless File.file?(File.join(File.dirname(path), 'build/edg/lib/libC.a'))
      abort "OPTCARROT_PROFILE_IR: #{path} has no Path B build (build/edg); set NFCXX to a built checkout's nfcxx"
    end
    path
  end

  # The gem's own compile flags as mruby gave them (a rake task writes them): the defines, include paths and language
  # standard, which must match the gcc objects (MRB_GRAY_STACK_SIZE is embedded in mrb_gc); gcc's -O and warnings are not
  # nfcxx's.
  def compile_flags(flags_file)
    File.read(flags_file).shellsplit.select { |f| f.start_with?('-D', '-I', '-std=') }
  end

  # Each translation unit in its own nfcxx process (the shards are the size the parallel gcc build splits them to).
  def compile(nfcxx, sources, flags, out_dir)
    FileUtils.mkdir_p(out_dir)
    started = Process.clock_gettime(Process::CLOCK_MONOTONIC)
    threads = sources.map do |src|
      obj = File.join(out_dir, "#{File.basename(src, '.*')}.o")
      Thread.new do
        out, status = Open3.capture2e(nfcxx, '--profile-ir', '-O2', *flags, '-c', src, '-o', obj)
        raise "nfcxx --profile-ir #{File.basename(src)} failed (#{status.exitstatus}):\n#{out[-4000..] || out}" unless status.success?

        obj
      end
    end
    objs = threads.map(&:value)
    puts format('profile-ir: %d translation units compiled by nfcxx --profile-ir in %.0f s', objs.size,
                Process.clock_gettime(Process::CLOCK_MONOTONIC) - started)
    objs
  end

  # The counters' runtime (lib/prof/nfcxx_ir.c), a C file without counters: gcc compiles it like the rest of mruby.
  def runtime(nfcxx, out_dir)
    obj = File.join(out_dir, 'nfcxx_ir_rt.o')
    src = File.join(File.dirname(nfcxx), 'lib/prof/nfcxx_ir.c')
    system(ENV['CC'] || 'cc', '-O2', '-c', src, '-o', obj, exception: true)
    obj
  end

  # The callgrind file's own summary line ("summary: N" or "totals: N").
  def total_ir(cg_file)
    File.foreach(cg_file) { |line| return Integer(Regexp.last_match(1)) if line =~ /\A(?:summary|totals): (\d+)/ }
    nil
  end
end
