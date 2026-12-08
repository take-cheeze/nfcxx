# frozen_string_literal: true
# Native executable builder shared by the driver helpers and script-world runner.
require 'fileutils'
require 'open3'
require 'rbconfig'
require 'shellwords'
require 'tmpdir'
require_relative 'mrbbc_runtime_cache'

module ScriptWorldMrbbcBuild
  def self.capture(*args, **options)
    out, err, status = Open3.capture3(*args, **options)
    $stderr.write(err)
    abort "build command failed (#{status.exitstatus || status.termsig})" unless status.success?
    out
  end

  # The lowerer's arguments of the gems of the build, as bc2cpp's mrbbc backend passes them (backend.rb).
  def self.gem_args
    args = ENV.key?('BC2CPP_MRBBC_GEMS') ? ["--gems=#{ENV['BC2CPP_MRBBC_GEMS']}"] : []
    args + ENV.fetch('BC2CPP_MRBBC_WITHOUT_GEMS', '').split(',').reject(&:empty?).map { |g| "--without-gem=#{g}" }
  end

  def self.build(sources:, output:, return_status: false, value: ENV.fetch('MRBBC_VALUE', '8'))
    root = File.expand_path('../../..', __dir__)
    output = File.expand_path(output)
    target = File.basename(output)
    output = File.dirname(output)
    raise ArgumentError, 'MRBBC_VALUE must be 8, 4 or 16' unless %w[8 4 16].include?(value)
    qbe = ENV.fetch('QBE', File.join(root, 'build/qbe/qbe'))
    abort 'run scripts/setup-qbe.sh first (or set QBE)' unless File.executable?(qbe)
    uv = Shellwords.split(capture('pkg-config', '--cflags', '--libs', 'libuv'))
    lower = ENV.fetch('BC2CPP_MRBBC_LOWER', File.join(root, 'build/mrbbc/mrbbc_lower'))
    abort "mrbbc lowerer not executable: #{lower}" if ENV.key?('BC2CPP_MRBBC_LOWER') && !File.executable?(lower)
    capture(File.join(root, 'scripts/setup-mrbbc.sh')) unless File.executable?(lower)
    onig_inc, onig_lib = capture(File.join(root, 'tests/mrbbc/runtime/onigmo.sh')).lines.map(&:chomp)
    FileUtils.mkdir_p(output)
    Dir.mktmpdir(".#{target}-", output) do |dir|
      env = ENV.keys.grep(/\A(?:BC2CPP_|OUT_DIR\z|OUT_SYMBOL\z|ONLY_OWNERS\z|OTHER_OWNERS\z|NATIVE_SRCS\z|FOREIGN_RUBY_SRCS\z)/)
               .to_h { |key| [key, nil] }
      env.merge!('BC2CPP_NO_MRBC' => '1', 'BC2CPP_WORLD_ROOT' => dir, 'OUT_DIR' => dir,
                 'OUT_SYMBOL' => 'program', 'BC2CPP_MRBBC_LOWER' => lower)
      # the build's gems reach the lowering, as they choose the runtime's gem parts below (gem_args)
      env.merge!(ENV.slice('BC2CPP_MRBBC_GEMS', 'BC2CPP_MRBBC_WITHOUT_GEMS'))
      ir = File.join(dir, 'program.ir')
      File.binwrite(ir, capture(env, RbConfig.ruby, File.join(root, 'bc2cpp/tools/bc2cpp/bc2cpp.rb'),
                               '--backend=mrbbc', "--mrbbc-value=#{value}",
                               *sources))
      ssa = File.join(dir, 'program.ssa')
      File.binwrite(ssa, capture(RbConfig.ruby, File.join(root, 'scripts/pathb-qbe-emit.rb'), ir))
      asm = File.join(dir, 'program.s')
      File.binwrite(asm, capture(qbe, ssa))
      runtime = File.join(root, 'tests/mrbbc/runtime')
      exe = File.join(dir, target)
      status_flag = return_status ? ['-DMRBBC_RETURN_STATUS=1'] : []
      cc = ENV.fetch('CC', 'cc')
      cflags = ['-std=c99', '-O2', "-DMRBBC_VALUE=#{value}", '-DMRBBC_LIBUV=1', *status_flag,
                *Shellwords.split(ENV.fetch('RT_CFLAGS', '')), "-I#{onig_inc}", *uv.grep(/\A-I/)]
      # The runtime's objects come from the cache (mrbbc_runtime_cache.rb): one compile per flag set, not one per program,
      # and mrbrt.c apart from its gem parts, so an edit to one gem's builtins compiles that part only, and a build without
      # the gem (BC2CPP_MRBBC_GEMS, BC2CPP_MRBBC_WITHOUT_GEMS) links without it.
      objects = begin
        removed = MrbbcRuntimeCache.removed_gems(lower, gem_args)
        [*MrbbcRuntimeCache.runtime_objects(cc, cflags, removed: removed), MrbbcRuntimeCache.object(cc, 'mrbrt_uv.c', cflags)]
      rescue MrbbcRuntimeCache::Error => e
        abort "build command failed: #{e.message}"
      end
      capture(cc, *cflags, asm, *objects, File.join(runtime, 'uv_driver.c'), onig_lib, *uv, '-lm', '-o', exe)
      File.rename(exe, File.join(output, target))
    end
    File.join(output, target)
  end
end
