# frozen_string_literal: true
# Native executable builder shared by the driver helpers and script-world runner.
require 'fileutils'
require 'open3'
require 'rbconfig'
require 'shellwords'
require 'tmpdir'
require_relative 'mrbbc_runtime_cache'
require_relative 'ractor_check'
require_relative 'reference_ruby'
require_relative '../../../scripts/pathb-cg'

module ScriptWorldMrbbcBuild
  def self.capture(*args, **options)
    out, err, status = Open3.capture3(*args, **options)
    $stderr.write(err)
    abort "build command failed (#{status.exitstatus || status.termsig})" unless status.success?
    out
  end

  ROOT = File.expand_path('../../..', __dir__)

  # the code generator (tools/pathb-cg, or the one that QBE names)
  CODEGEN = File.join(ROOT, 'scripts/mrbbc-codegen')

  def self.ensure_codegen
    system(CODEGEN, '--check') or abort 'no code generator (above)'
    CODEGEN
  end

  # what the generator is made of: the script, and tools/pathb-cg's sources (which are built when they changed) or QBE's file
  def self.codegen_inputs
    return [CODEGEN, codegen_exe] unless ENV['QBE'].to_s.empty?

    [CODEGEN, File.join(ROOT, 'scripts/pathb-cg.rb'), *PathbCg.sources]
  end

  # the code generator's executable and the mrbbc lowerer a build runs (QBE and BC2CPP_MRBBC_LOWER override them)
  def self.codegen_exe = ENV['QBE'].to_s.empty? ? PathbCg::BIN : ENV['QBE']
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

  # The json library of a compiled program: its Ruby half is compiled before the program (JSON_PRELUDE), and the parser and
  # the string quoting are nfcpoly's, linked from JSON_HOST (tests/mrbbc/runtime/mrbrt_json.h).
  RACTOR_PRELUDE = File.join(ROOT, 'tests/mrbbc/runtime/ractor_prelude.rb')
  JSON_PRELUDE = File.join(ROOT, 'tests/mrbbc/runtime/json_prelude.rb')
  JSON_HOST = File.join(ROOT, 'tests/mrbbc/runtime/mrbrt_json.cpp')
  JSON_CXXFLAGS = ['-std=c++17', '-O2'].freeze
  JSON_REQUIRE = /^\s*require\s*\(?\s*(?:"json"|'json')/
  JSON_USE = /\bJSON\b|\.to_json\b/
  JSON_OWN = /^\s*(?:module|class)\s+JSON\b|\bJSON\s*=[^=~]/

  # whether SOURCES get it: one of them requires json, one uses it, and none defines a JSON of its own
  def self.json?(sources)
    # (a part of a file is PATH#LINES, scripts/mrbbc-split-requires.rb's)
    texts = sources.map { |path| File.binread(File.file?(path) ? path : path.sub(/#[^#]*\z/, '')) }
    texts.any?(JSON_REQUIRE) && texts.any?(JSON_USE) && texts.none?(JSON_OWN)
  end

  # The Path B IR of SOURCES (in load order): bc2cpp's mrbbc backend, mrbc_rb then LOWER, the first step of a build, and what
  # nfcast-rb interprets (scripts/mrbbc-run.rb runs it there while the build goes on). DIR is a scratch directory (bc2cpp's
  # world root). RECORD and RECORD_ENV: the ruby options and environment that make the step list the files it loaded.
  # CLOSED_NATIVE: the file of the core constants the program reads once at its start, or nil.
  # Aborts (SystemExit) when the lowering fails or refuses the program.
  def self.lower_ir(sources:, dir:, value: ENV.fetch('MRBBC_VALUE', '8'), lower: ensure_lower, record: [], record_env: {}, flags: [],
                   closed_native: nil, module_natives: nil, type_flow_in: nil, float_inline: true,
                   const_final: true, threads: false, runtime_ractor: threads)
    env = ENV.keys.grep(/\A(?:BC2CPP_|OUT_DIR\z|OUT_SYMBOL\z|ONLY_OWNERS\z|OTHER_OWNERS\z|NATIVE_SRCS\z|FOREIGN_RUBY_SRCS\z)/)
             .to_h { |key| [key, nil] }
    env.merge!('BC2CPP_NO_MRBC' => '1', 'BC2CPP_WORLD_ROOT' => dir, 'OUT_DIR' => dir,
               'OUT_SYMBOL' => 'program', 'BC2CPP_MRBBC_LOWER' => lower)
    # the build's gems reach the lowering, as they choose the runtime's gem parts the build links (gem_args)
    env.merge!(ENV.slice('BC2CPP_MRBBC_GEMS', 'BC2CPP_MRBBC_WITHOUT_GEMS', 'BC2CPP_MRBBC_UNUSED_GEMS', 'BC2CPP_MRBBC_NO_CONST_FINAL'))
    env['BC2CPP_MRBBC_NO_CONST_FINAL'] = '1' unless const_final
    env['BC2CPP_MRBBC_CLOSED_NATIVE'] = closed_native if closed_native
    env['BC2CPP_MRBBC_MODULE_NATIVES'] = module_natives if module_natives
    env['BC2CPP_MRBBC_TYPE_FLOW_IN'] = type_flow_in if type_flow_in
    env['BC2CPP_MRBBC_NO_FLT_INLINE'] = '1' unless float_inline
    env['BC2CPP_MRBBC_THREAD_CELLS'] = '1' if threads
    # several sources are a closed list (every file a `require` names is among them): a require loads nothing the program lacks
    env['MRBBC_CLOSED_REQUIRES'] = '1' if sources.size > 1
    sources = [JSON_PRELUDE, *sources] if json?(sources)
    # (aborts on a block that a ractor cannot run in isolation). RUNTIME_RACTOR: Ractor is the runtime's own, whose blocks
    # run on threads and read the starter's variables (docs/notes/mrbbc-ractor.md), or which raises NotImplementedError where
    # the runtime has no threads (THREADS false); no prelude, no check
    sources = [RACTOR_PRELUDE, *sources] if !runtime_ractor && RactorCheck.uses?(sources)
    ruby_env, ruby = self.ruby
    # a Ruby script without the .rb extension (scripts/pathb-ssa-build) is still Ruby source
    input = sources.all? { |path| File.extname(path) == '.rb' } ? [] : ['--input=ruby']
    capture(ruby_env.merge(env, record_env), *ruby, *record, File.join(ROOT, 'bc2cpp/tools/bc2cpp/bc2cpp.rb'),
            "--mrbbc-value=#{value}", *flags, *input, *sources)
  end

  # inputs: an Array, or nil. When given, the build appends every file it read to it: the Ruby files its Ruby steps loaded
  # (bc2cpp, pathb-qbe-emit.rb), the runtime's C files, the code generator, the lowerer executable and the Onigmo archive
  # (scripts/setup-mrbbc-scripts.rb writes them into the helper's stamp).
  # ir_output: a path to keep the program's Path B IR at (in OUTPUT's file system), or nil.
  # ir: the program's Path B IR, already lowered (a world image's, scripts/mrbbc-world-image.rb --ir), in place of SOURCES'.
  # extra_c: C files linked into the program (a world image's --embed file: the program starts from the image).
  # emitter: an executable that emits the assembly's IL in place of scripts/pathb-qbe-emit.rb under Ruby (native_emitter), or nil.
  # MRBBC_BACKEND=c: the program is emitted as C (scripts/pathb-c-emit.rb) and compiled by CC (MRBBC_C_CFLAGS, default -O2)
  # in place of QBE: a slower build of faster code (docs/notes/mrbbc-run.md).
  def self.backend
    backend = ENV.fetch('MRBBC_BACKEND', 'qbe')
    abort "MRBBC_BACKEND is qbe or c, not #{backend}" unless %w[qbe c].include?(backend)
    backend
  end

  # The native build of scripts/pathb-qbe-emit.rb where scripts/mrb.rb has a fresh one, else nil: the same output in a fraction of the
  # time, which is most of a build's, for a test that builds many programs.
  def self.native_emitter
    return nil if backend == 'c'

    exe = capture(RbConfig.ruby, File.join(ROOT, 'scripts/mrb.rb'), '--which', File.join(ROOT, 'scripts/pathb-qbe-emit.rb')).strip
    exe.empty? ? nil : exe
  end

  # the C declarations of a --module-natives table's entry points
  def self.module_shims(table, header)
    rows = File.readlines(table).map(&:split).reject { |row| row.empty? || row[0].start_with?('#') }
    File.write(header, rows.map { |_, _, symbol, arity| "int nfcx_modfn_#{symbol}(MV *ret#{', MV *' * arity.to_i});\n" }.join)
  end

  def self.build(sources:, output:, return_status: false, value: ENV.fetch('MRBBC_VALUE', '8'), inputs: nil, ir_output: nil,
                 ir: nil, extra_c: [], rt_cflags: ENV.fetch('RT_CFLAGS', ''), closed_native: nil, emitter: nil,
                 module_natives: nil, type_flow_in: nil, float_inline: true, const_final: true, threads: false,
                 runtime_ractor: threads)
    root = ROOT
    output = File.expand_path(output)
    target = File.basename(output)
    output = File.dirname(output)
    raise ArgumentError, 'MRBBC_VALUE must be 8, 4 or 16' unless %w[8 4 16].include?(value)
    c_backend = backend == 'c'
    codegen = c_backend ? nil : ensure_codegen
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
                                   closed_native: closed_native, module_natives: module_natives, type_flow_in: type_flow_in,
                                   float_inline: float_inline, const_final: const_final, threads: threads,
                                   runtime_ractor: runtime_ractor))
      ssa = File.join(dir, 'program.ssa')
      ruby_env, ruby = self.ruby
      native = emitter
      emitter = File.join(root, c_backend ? 'scripts/pathb-c-emit.rb' : 'scripts/pathb-qbe-emit.rb')
      emit = native ? [native] : [ruby_env.merge(record_env), *ruby, *record, emitter]
      c_file = File.join(dir, 'program.c')
      File.binwrite(c_backend ? c_file : ssa, capture(*emit, ir))
      asm = File.join(dir, 'program.s')
      File.binwrite(asm, capture(codegen, ssa)) unless c_backend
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
        module_shims(module_natives, File.join(dir, 'nfcx_modfn_shims.h')) if module_natives
        capture(cc, '-std=c99', '-w', *Shellwords.split(ENV.fetch('MRBBC_C_CFLAGS', '-O2')), "-DMRBBC_VALUE=#{value}",
                *Shellwords.split(rt_cflags), "-I#{runtime}", "-I#{dir}", '-c', '-o', asm, c_file)
      end
      json = json?(sources)
      begin
        cxx = ENV.fetch('CXX', 'c++')
        objects << MrbbcRuntimeCache.object(cxx, JSON_HOST, JSON_CXXFLAGS) if json
      rescue MrbbcRuntimeCache::Error => e
        abort "build command failed: #{e.message}"
      end
      # (extra_c may include the runtime's header, and open libraries itself)
      capture(cc, *cflags, *MrbbcRuntimeCache.pgo_link_flags, *(extra_c.empty? ? [] : ["-I#{runtime}"]), asm, *objects, *extra_c, File.join(runtime, 'uv_driver.c'),
              onig_lib, *uv, '-lm', *(extra_c.empty? ? [] : ['-ldl']),
              *(json ? ['-lstdc++'] : []), '-o', exe)
      if inputs
        loaded = File.file?(features) ? File.readlines(features, chomp: true) : nil
        # without the list (a step that left through exit!), every Ruby file of the compiler counts
        loaded ||= Dir[File.join(root, 'bc2cpp/tools/{bc2cpp,mrbc_rb}/**/*.rb'), emitter]
        inputs.concat(loaded.reject(&:empty?), [File.join(root, 'bc2cpp/tools/bc2cpp/bc2cpp.rb'), __FILE__,
                                                File.join(__dir__, 'mrbbc_runtime_cache.rb'), File.join(__dir__, 'record_features.rb'), File.join(__dir__, 'ractor_check.rb')],
                      c_dependencies(cc, [*cflags, "-I#{runtime}"],
                                     ['mrbrt.c', *MrbbcRuntimeCache::GEM_PARTS.values, 'uv_driver.c'].map { |c| File.join(runtime, c) } +
                                       MrbbcRuntimeCache.host_sources),
                      (c_backend ? [] : codegen_inputs), [lower, onig_lib], lower_sources)
        inputs.concat([JSON_PRELUDE], MrbbcRuntimeCache.includes(JSON_HOST, false)) if json
        inputs.concat(extra_c, [module_natives].compact)
      end
      File.rename(exe, File.join(output, target))
      File.rename(ir, ir_output) if ir_output
    end
    File.join(output, target)
  end
end
