# frozen_string_literal: true
# Native executable builder shared by the driver helpers and script-world runner.
require 'fileutils'
require 'open3'
require 'rbconfig'
require 'shellwords'
require 'tmpdir'
require_relative 'mrbbc_runtime_cache'
require_relative 'ractor_check'
require_relative 'thread_ractor_check'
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
                   const_final: true, rt_cflags: nil, threads: false, closed_requires: false, refuse_core_redef: false)
    env = ENV.keys.grep(/\A(?:BC2CPP_|OUT_DIR\z|OUT_SYMBOL\z|ONLY_OWNERS\z|OTHER_OWNERS\z|NATIVE_SRCS\z|FOREIGN_RUBY_SRCS\z)/)
             .to_h { |key| [key, nil] }
    env.merge!('BC2CPP_NO_MRBC' => '1', 'BC2CPP_WORLD_ROOT' => dir, 'OUT_DIR' => dir,
               'OUT_SYMBOL' => 'program', 'BC2CPP_MRBBC_LOWER' => lower)
    # the build's gems reach the lowering, as they choose the runtime's gem parts the build links (gem_args)
    env.merge!(ENV.slice('BC2CPP_MRBBC_GEMS', 'BC2CPP_MRBBC_WITHOUT_GEMS', 'BC2CPP_MRBBC_UNUSED_GEMS', 'BC2CPP_MRBBC_NO_CONST_FINAL',
                         'BC2CPP_MRBBC_ATTR_LINK', 'BC2CPP_MRBBC_NO_ATTR_LINK', 'BC2CPP_MRBBC_NO_VER_KERNEL', 'BC2CPP_MRBBC_NO_VER_HOIST',
                         'BC2CPP_MRBBC_NO_ITER_RANGE_STEP',
                         'BC2CPP_MRBBC_NO_FLONUM',
                         'BC2CPP_MRBBC_REFUSE_CORE_REDEF',
                         'BC2CPP_MRBBC_NO_NUM_SHORT',
                         'BC2CPP_MRBBC_NO_ITER_RANGE_TEMP',
                         'BC2CPP_MRBBC_NO_FLT_ROUND',
                         'BC2CPP_MRBBC_NO_CONST_NARROW',
                         'BC2CPP_MRBBC_NO_FLOW_CORE_RESULTS',
                         'BC2CPP_MRBBC_NO_FLOW_MAP_SITES', 'BC2CPP_MRBBC_NO_FLOW_ITER_PARAMS',
                         'BC2CPP_MRBBC_NO_FLOW_INT_OPS', 'BC2CPP_MRBBC_NO_FLOW_NIL_ARITH',
                         'BC2CPP_MRBBC_CHECK_CORE_RESULTS',
                         'BC2CPP_MRBBC_NO_STRUCT_FLOW', 'BC2CPP_MRBBC_NO_ROW_DISPATCH',
                         'BC2CPP_MRBBC_NO_UNPACK_KINDS', 'BC2CPP_MRBBC_NO_UNPACK1_KINDS', 'BC2CPP_MRBBC_NO_INT_ITER_DROP', 'BC2CPP_MRBBC_NO_ARRAY_NEW', 'BC2CPP_MRBBC_NO_INIT_FREE_BLOCKS', 'BC2CPP_MRBBC_NO_FE_LAST_WRITE'))
    env['BC2CPP_MRBBC_NO_CONST_FINAL'] = '1' unless const_final
    env['BC2CPP_MRBBC_REFUSE_CORE_REDEF'] = '1' if refuse_core_redef
    env['BC2CPP_MRBBC_CLOSED_NATIVE'] = closed_native if closed_native
    env['BC2CPP_MRBBC_MODULE_NATIVES'] = module_natives if module_natives
    env['BC2CPP_MRBBC_TYPE_FLOW_IN'] = type_flow_in if type_flow_in
    env['BC2CPP_MRBBC_NO_FLT_INLINE'] = '1' unless float_inline
    # the runtime's options choose the lowering's (backend.rb: counts, source positions, threads): the build's own, not only the
    # environment's
    if rt_cflags || threads
      base_rt = rt_cflags || ENV.fetch('RT_CFLAGS', '')
      base_rt = "#{base_rt} -DMRBBC_THREADS=1".strip if threads && !base_rt.include?('-DMRBBC_THREADS=1')
      env['RT_CFLAGS'] = base_rt
    end
    # several sources are a closed list (every file a `require` names is among them): a require loads nothing the program lacks.
    # closed_requires says the same of one source (a bundle with its files inlined, whose other requires name no file of it)
    env['MRBBC_CLOSED_REQUIRES'] = '1' if sources.size > 1 || closed_requires
    sources = [JSON_PRELUDE, *sources] if json?(sources)
    # (aborts on a block that changes a variable under a thread that reads it)
    ThreadRactorCheck.check!(sources)
    # (aborts on a block that a ractor cannot run in isolation)
    sources = [RACTOR_PRELUDE, *sources] if RactorCheck.uses?(sources)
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
  # MRBBC_BACKEND: qbe, the only one (the code generator behind the QBE IL, tools/pathb-cg). There was a `c` (the program as
  # C through CC): no host build goes through a C compiler now.
  def self.backend
    backend = ENV.fetch('MRBBC_BACKEND', 'qbe')
    abort 'MRBBC_BACKEND=c is gone: a host build compiles the program with tools/pathb-cg, no C compiler' if backend == 'c'
    abort "MRBBC_BACKEND is qbe, not #{backend}" unless backend == 'qbe'
    backend
  end

  # MRBBC_SPLIT_BYTES=N: from N bytes of IR (64 MB) the program is built by scripts/pathb-qbe-split.rb, in many files, each
  # compiled and assembled by tools/pathb-cg in a process of its own (a closed world's IL is too large for one run), and the
  # link leaves out what nothing refers to and the symbol table (MRBBC_KEEP_SYMBOLS=1 keeps it, for a profiler).
  def self.split_bytes = ENV.fetch('MRBBC_SPLIT_BYTES', (64 << 20).to_s).to_i

  # The native build of scripts/pathb-qbe-emit.rb where scripts/mrb.rb has a fresh one, else nil: the same output in a fraction of the
  # time, which is most of a build's, for a test that builds many programs.
  def self.native_emitter
    backend
    exe = capture(RbConfig.ruby, File.join(ROOT, 'scripts/mrb.rb'), '--which', File.join(ROOT, 'scripts/pathb-qbe-emit.rb')).strip
    exe.empty? ? nil : exe
  end

  def self.build(sources:, output:, return_status: false, value: ENV.fetch('MRBBC_VALUE', '8'), inputs: nil, ir_output: nil,
                 ir: nil, extra_c: [], rt_cflags: ENV.fetch('RT_CFLAGS', ''), closed_native: nil, emitter: nil,
                 module_natives: nil, type_flow_in: nil, float_inline: true, const_final: true, threads: false,
                 closed_requires: false, refuse_core_redef: false)
    root = ROOT
    output = File.expand_path(output)
    target = File.basename(output)
    output = File.dirname(output)
    raise ArgumentError, 'MRBBC_VALUE must be 8, 4 or 16' unless %w[8 4 16].include?(value)
    backend
    codegen = ensure_codegen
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
                                   float_inline: float_inline, const_final: const_final, rt_cflags: rt_cflags, threads: threads,
                                   closed_requires: closed_requires, refuse_core_redef: refuse_core_redef))
      ssa = File.join(dir, 'program.ssa')
      ruby_env, ruby = self.ruby
      native = emitter
      emitter = File.join(root, 'scripts/pathb-qbe-emit.rb')
      emit = native ? [native] : [ruby_env.merge(record_env), *ruby, *record, emitter]
      asm = File.join(dir, 'program.s')
      split = File.size(ir) >= split_bytes
      link_flags = []
      if split
        parts = File.join(dir, 'parts')
        capture(ruby_env.merge(record_env), *ruby, *record, File.join(root, 'scripts/pathb-qbe-split.rb'), "--cg=#{codegen}", ir, parts)
        asm = "@#{File.join(parts, 'objects.txt')}"
        link_flags = RbConfig::CONFIG['host_os'].include?('darwin') ? ['-Wl,-dead_strip'] : ['-Wl,--gc-sections']
        link_flags << '-s' unless ENV['MRBBC_KEEP_SYMBOLS'] == '1'
      else
        File.binwrite(ssa, capture(*emit, ir))
        if ENV['QBE'].to_s.empty?
          asm = File.join(dir, 'program.o')
          capture(codegen, '--obj', '-o', asm, ssa)
        else
          File.binwrite(asm, capture(codegen, ssa))
        end
      end
      runtime = File.join(root, 'tests/mrbbc/runtime')
      exe = File.join(dir, target)
      status_flag = return_status ? ['-DMRBBC_RETURN_STATUS=1'] : []
      cc = ENV.fetch('CC', 'cc')
      cflags = ['-std=c99', '-O2', "-DMRBBC_VALUE=#{value}", '-DMRBBC_LIBUV=1', *status_flag,
                *(ENV['BC2CPP_MRBBC_NO_FLONUM'] == '1' ? ['-DMRBBC_FLONUM=0'] : []),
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
      json = json?(sources)
      begin
        cxx = ENV.fetch('CXX', 'c++')
        objects << MrbbcRuntimeCache.object(cxx, JSON_HOST, JSON_CXXFLAGS) if json
      rescue MrbbcRuntimeCache::Error => e
        abort "build command failed: #{e.message}"
      end
      # (extra_c may include the runtime's header, and open libraries itself)
      capture(cc, *cflags, *MrbbcRuntimeCache.pgo_link_flags, *link_flags, *(extra_c.empty? ? [] : ["-I#{runtime}"]), asm, *objects, *extra_c, File.join(runtime, 'uv_driver.c'),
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
                      codegen_inputs, [lower, onig_lib], lower_sources)
        inputs << File.join(root, 'scripts/pathb-qbe-split.rb') if split
        inputs.concat([JSON_PRELUDE], MrbbcRuntimeCache.includes(JSON_HOST, false)) if json
        inputs.concat(extra_c, [module_natives].compact)
      end
      File.rename(exe, File.join(output, target))
      File.rename(ir, ir_output) if ir_output
    end
    File.join(output, target)
  end
end
