# frozen_string_literal: true
# Native executable builder shared by the driver helpers and script-world runner.
require 'fileutils'
require 'open3'
require 'rbconfig'
require 'shellwords'
require 'tmpdir'
require_relative 'mrbbc_runtime_cache'
require_relative 'reference_ruby'

module ScriptWorldMrbbcBuild
  def self.capture(*args, **options)
    out, err, status = Open3.capture3(*args, **options)
    $stderr.write(err)
    abort "build command failed (#{status.exitstatus || status.termsig})" unless status.success?
    out
  end

  ROOT = File.expand_path('../../..', __dir__)

  # the QBE and the mrbbc lowerer a build runs (QBE and BC2CPP_MRBBC_LOWER override them)
  def self.qbe = ENV.fetch('QBE', File.join(ROOT, 'build/qbe/qbe'))
  def self.lower = ENV.fetch('BC2CPP_MRBBC_LOWER', File.join(ROOT, 'build/mrbbc/mrbbc_lower'))

  # The sources of the lowerer (scripts/setup-mrbbc.sh builds them).
  def self.lower_sources = Dir[File.join(ROOT, 'tools/mrbbc/*.{cpp,hpp,inc}')].sort

  # the files the C SOURCES read (cc -MM: the sources and the headers they include, system headers excepted)
  def self.c_dependencies(cc, cflags, sources)
    capture(cc, *cflags, '-MM', *sources).gsub("\\\n", ' ').split.reject { |word| word.end_with?(':') }.uniq
  end

  # The lowerer's arguments of the gems of the build, as bc2cpp's mrbbc backend passes them (backend.rb).
  def self.gem_args
    args = ENV.key?('BC2CPP_MRBBC_GEMS') ? ["--gems=#{ENV['BC2CPP_MRBBC_GEMS']}"] : []
    args + ENV.fetch('BC2CPP_MRBBC_WITHOUT_GEMS', '').split(',').reject(&:empty?).map { |g| "--without-gem=#{g}" }
  end

  # [env, argv prefix] of the Ruby steps (the lowering and the emitter): under Bundler, Ruby with the bundle's load path and
  # without RubyGems (reference_ruby.rb), so a step does not resolve the Gemfile again (~130 ms of each step's ~200 ms);
  # the same gem files load, so the IR and the assembly are the same
  def self.ruby = ScriptWorldReferenceRuby.command

  # the lowerer, the default one (re)built when it is missing or older than its sources
  def self.ensure_lower
    lower = self.lower
    abort "mrbbc lowerer not executable: #{lower}" if ENV.key?('BC2CPP_MRBBC_LOWER') && !File.executable?(lower)
    if !ENV.key?('BC2CPP_MRBBC_LOWER') &&
       (!File.executable?(lower) || lower_sources.any? { |src| File.mtime(src) > File.mtime(lower) })
      capture(File.join(ROOT, 'scripts/setup-mrbbc.sh'))
    end
    lower
  end

  # The Path B IR of SOURCES (in load order): bc2cpp's mrbbc backend, mrbc_rb then LOWER, the first step of a build, and what
  # nfcast-rb interprets (scripts/mrbbc-run.rb runs it there while the build goes on). DIR is a scratch directory (bc2cpp's
  # world root). RECORD and RECORD_ENV: the ruby options and environment that make the step list the files it loaded.
  # CLOSED_NATIVE: the file of the core constants the program reads once at its start, or nil.
  # Aborts (SystemExit) when the lowering fails or refuses the program.
  def self.lower_ir(sources:, dir:, value: ENV.fetch('MRBBC_VALUE', '8'), lower: ensure_lower, record: [], record_env: {}, flags: [],
                    closed_native: nil)
    env = ENV.keys.grep(/\A(?:BC2CPP_|OUT_DIR\z|OUT_SYMBOL\z|ONLY_OWNERS\z|OTHER_OWNERS\z|NATIVE_SRCS\z|FOREIGN_RUBY_SRCS\z)/)
             .to_h { |key| [key, nil] }
    env.merge!('BC2CPP_NO_MRBC' => '1', 'BC2CPP_WORLD_ROOT' => dir, 'OUT_DIR' => dir,
               'OUT_SYMBOL' => 'program', 'BC2CPP_MRBBC_LOWER' => lower)
    # the build's gems reach the lowering, as they choose the runtime's gem parts the build links (gem_args)
    env.merge!(ENV.slice('BC2CPP_MRBBC_GEMS', 'BC2CPP_MRBBC_WITHOUT_GEMS', 'BC2CPP_MRBBC_UNUSED_GEMS'))
    env['BC2CPP_MRBBC_CLOSED_NATIVE'] = closed_native if closed_native
    # several sources are a closed list (every file a `require` names is among them): a require loads nothing the program lacks
    env['MRBBC_CLOSED_REQUIRES'] = '1' if sources.size > 1
    ruby_env, ruby = self.ruby
    # a Ruby script without the .rb extension (scripts/pathb-ssa-build) is still Ruby source
    input = sources.all? { |path| File.extname(path) == '.rb' } ? [] : ['--input=ruby']
    capture(ruby_env.merge(env, record_env), *ruby, *record, File.join(ROOT, 'bc2cpp/tools/bc2cpp/bc2cpp.rb'),
            "--mrbbc-value=#{value}", *flags, *input, *sources)
  end

  # inputs: an Array, or nil. When given, the build appends every file it read to it: the Ruby files its Ruby steps loaded
  # (bc2cpp, pathb-qbe-emit.rb), the runtime's C files, the QBE and lowerer executables and the Onigmo archive
  # (scripts/setup-mrbbc-scripts.rb writes them into the helper's stamp).
  # ir_output: a path to keep the program's Path B IR at (in OUTPUT's file system), or nil.
  # ir: the program's Path B IR, already lowered (a world image's, scripts/mrbbc-world-image.rb --ir), in place of SOURCES'.
  # extra_c: C files linked into the program (a world image's --embed file: the program starts from the image).
  # MRBBC_BACKEND=c: the program is emitted as C (scripts/pathb-c-emit.rb) and compiled by CC (MRBBC_C_CFLAGS, default -O2)
  # in place of QBE: a slower build of faster code (docs/notes/mrbbc-run.md).
  def self.backend
    backend = ENV.fetch('MRBBC_BACKEND', 'qbe')
    abort "MRBBC_BACKEND is qbe or c, not #{backend}" unless %w[qbe c].include?(backend)
    backend
  end

  def self.build(sources:, output:, return_status: false, value: ENV.fetch('MRBBC_VALUE', '8'), inputs: nil, ir_output: nil,
                 ir: nil, extra_c: [], rt_cflags: ENV.fetch('RT_CFLAGS', ''), closed_native: nil)
    root = ROOT
    output = File.expand_path(output)
    target = File.basename(output)
    output = File.dirname(output)
    raise ArgumentError, 'MRBBC_VALUE must be 8, 4 or 16' unless %w[8 4 16].include?(value)
    qbe = self.qbe
    c_backend = backend == 'c'
    abort 'run scripts/setup-qbe.sh first (or set QBE)' unless c_backend || File.executable?(qbe)
    uv = MrbbcRuntimeCache.host_libraries(method(:capture))
    lower = ensure_lower
    onig_inc, onig_lib = capture(File.join(root, 'tests/mrbbc/runtime/naraku.sh')).lines.map(&:chomp)
    FileUtils.mkdir_p(output)
    Dir.mktmpdir(".#{target}-", output) do |dir|
      # the Ruby steps list the files they load (record_features.rb) when the caller wants the inputs
      features = File.join(dir, 'features')
      record = inputs ? ['-r', File.join(__dir__, 'record_features.rb')] : []
      record_env = inputs ? { 'MRBBC_BUILD_FEATURES' => features } : { 'MRBBC_BUILD_FEATURES' => nil }
      lowered = ir
      ir = File.join(dir, 'program.ir')
      File.binwrite(ir, lowered ? File.binread(lowered) :
                          lower_ir(sources: sources, dir: dir, value: value, lower: lower, record: record, record_env: record_env,
                                   closed_native: closed_native))
      ssa = File.join(dir, 'program.ssa')
      ruby_env, ruby = self.ruby
      emitter = File.join(root, c_backend ? 'scripts/pathb-c-emit.rb' : 'scripts/pathb-qbe-emit.rb')
      c_file = File.join(dir, 'program.c')
      File.binwrite(c_file, capture(ruby_env.merge(record_env), *ruby, *record, emitter, ir)) if c_backend
      c_backend || File.binwrite(ssa, capture(ruby_env.merge(record_env), *ruby, *record, File.join(root, 'scripts/pathb-qbe-emit.rb'), ir))
      # MRBBC_FRAME_REGS=1: the registers of the methods' frames in temporaries (its constants are MRBBC_VALUE=8's, and frames
      # that count references (MRBBC_RC_ROOTS) need every store)
      frame_regs = !c_backend && ENV['MRBBC_FRAME_REGS'] == '1' && value == '8' && !rt_cflags.include?('MRBBC_RC_ROOTS')
      if frame_regs
        require File.join(root, 'scripts/pathb-qbe-frame')
        File.binwrite(ssa, PathbQbeFrame.run(File.read(ssa)))
      end
      asm = File.join(dir, 'program.s')
      File.binwrite(asm, capture(qbe, ssa)) unless c_backend
      runtime = File.join(root, 'tests/mrbbc/runtime')
      exe = File.join(dir, target)
      status_flag = return_status ? ['-DMRBBC_RETURN_STATUS=1'] : []
      cc = ENV.fetch('CC', 'cc')
      cflags = ['-std=c99', '-O2', "-DMRBBC_VALUE=#{value}", '-DMRBBC_LIBUV=1', *status_flag,
                *Shellwords.split(rt_cflags), "-I#{onig_inc}", *uv.grep(/\A-I/)]
      # The runtime's objects come from the cache (mrbbc_runtime_cache.rb): one compile per flag set, not one per program,
      # and mrbrt.c apart from its gem parts, so an edit to one gem's builtins compiles that part only, and a build without
      # the gem (BC2CPP_MRBBC_GEMS, BC2CPP_MRBBC_WITHOUT_GEMS) links without it.
      objects = begin
        # BC2CPP_MRBBC_UNUSED_GEMS=1: and the gems the program cannot name, which its lowering took out (its RITE file)
        unused = ENV['BC2CPP_MRBBC_UNUSED_GEMS'] == '1' && !lowered ? ['--without-unused-gems', File.join(dir, 'program.mrb')] : []
        removed = MrbbcRuntimeCache.removed_gems(lower, gem_args + unused)
        [*MrbbcRuntimeCache.runtime_objects(cc, cflags, removed: removed), *MrbbcRuntimeCache.host_objects(cc, cflags)]
      rescue MrbbcRuntimeCache::Error => e
        abort "build command failed: #{e.message}"
      end
      if c_backend
        asm = File.join(dir, 'program.o')
        capture(cc, '-std=c99', '-w', *Shellwords.split(ENV.fetch('MRBBC_C_CFLAGS', '-O2')), "-DMRBBC_VALUE=#{value}",
                *Shellwords.split(rt_cflags), "-I#{runtime}", '-c', '-o', asm, c_file)
      end
      capture(cc, *cflags, asm, *objects, *extra_c, File.join(runtime, 'uv_driver.c'), onig_lib, *uv, '-lm', '-o', exe)
      if inputs
        loaded = File.file?(features) ? File.readlines(features, chomp: true) : nil
        # without the list (a step that left through exit!), every Ruby file of the compiler counts
        loaded ||= Dir[File.join(root, 'bc2cpp/tools/{bc2cpp,mrbc_rb}/**/*.rb'), emitter]
        inputs.concat(loaded.reject(&:empty?), [File.join(root, 'bc2cpp/tools/bc2cpp/bc2cpp.rb'), __FILE__,
                                                File.join(__dir__, 'mrbbc_runtime_cache.rb'), File.join(__dir__, 'record_features.rb')],
                      c_dependencies(cc, [*cflags, "-I#{runtime}"],
                                     ['mrbrt.c', *MrbbcRuntimeCache::GEM_PARTS.values, 'uv_driver.c'].map { |c| File.join(runtime, c) } +
                                       MrbbcRuntimeCache.host_sources),
                      [*(c_backend ? [] : [qbe]), lower, onig_lib], lower_sources)
        inputs << File.join(root, 'scripts/pathb-qbe-frame.rb') if frame_regs
      end
      File.rename(exe, File.join(output, target))
      File.rename(ir, ir_output) if ir_output
    end
    File.join(output, target)
  end
end
