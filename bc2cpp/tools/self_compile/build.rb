#!/usr/bin/env ruby
# frozen_string_literal: true

unless RUBY_ENGINE == 'ruby' && RUBY_VERSION.start_with?('4.') &&
       defined?(RubyVM::YJIT) && RubyVM::YJIT.enabled?
  abort 'bc2cpp self compilation requires CRuby 4 with YJIT; set BC2CPP_HOST_RUBY to that ruby executable'
end

require 'digest'
require 'fileutils'
require 'json'
require 'rbconfig'
require 'shellwords'
require_relative '../bc2cpp/world_root'
require_relative '../bc2cpp/bake_sources'
require_relative '../bc2cpp/scan_cache'
require_relative '../bc2cpp/toolchain'
require_relative '../bc2cpp/native_ast_source'
require_relative '../bc2cpp/compiled_gems'
require_relative '../../host-libs/mruby-bc2cpp-runner/mrblib/runner'
require_relative 'artifacts'
require_relative 'image'

tree = BC2CPP_TREE_ROOT
repo = File.dirname(tree)
world = BC2CPP_WORLD_ROOT
out = File.expand_path(ENV.fetch('BC2CPP_SELF_BUILD_DIR', File.join(repo, 'build', 'bc2cpp-self')))
FileUtils.mkdir_p(out)
lock = File.open(File.join(out, '.lock'), 'w')
lock.flock(File::LOCK_EX)
# scripts/bc2cpp runs the image only while its stamp holds (image.rb); a rebuild withdraws it until the image links.
FileUtils.rm_f(File.join(out, Bc2cppSelfImage::STAMP))

config = File.join(tree, 'host-libs/mruby-bc2cpp-runner/build_config.rb')
bootstrap = File.join(out, 'bootstrap')
manifest_path = File.join(out, 'runtime.json')
compiler = ENV.fetch('BC2CPP_SELF_CXX', File.join(repo, 'nfcxx'))
common = {
  'LD' => nil, 'BC2CPP_WORLD_ROOT' => world, 'BC2CPP_TREE_ROOT' => tree,
  'MRUBY_CONFIG' => config, 'BC2CPP_RUNNER_OPT' => '1', 'BC2CPP_RUNNER_CXX' => compiler,
  'NFCXX_BACKEND' => ENV.fetch('NFCXX_BACKEND', 'gcc')
}
jobs = Integer(ENV.fetch('BC2CPP_BUILD_JOBS', '8'))
build = lambda do |env, log, *tasks|
  File.open(log, 'w') do |io|
    # -j limits workers; -m lets ordinary file-task prerequisites use them.
    # Keep top-level tasks ordered (the manifest reads completed gem outputs).
    # Rake's -j N starts N - 1 pool threads, and the invoking thread mostly waits, so -j(JOBS + 1) gives JOBS workers.
    # With -j8 the 16 units of the generated C++ compiled 7 at a time, as 7 + 7 + 2: the last two ran alone for 40 s
    # on a 4-core host, and the native build took 201 to 206 s; as 8 + 8 it took 189 to 195 s.
    ok = system(common.merge(env), RbConfig.ruby, '-S', 'rake', '-m', "-j#{jobs + 1}", *tasks,
                chdir: File.join(world, '3rd/mruby'), out: io, err: io)
    abort "bc2cpp self build failed; see #{log}" unless ok
  end
end

warn 'bc2cpp-self: building bootstrap runtime'
build.call({ 'MRUBY_BUILD_DIR' => bootstrap, 'BC2CPP_RUNNER_MANIFEST' => manifest_path,
             'BC2CPP_RUNNER_SELF' => nil, 'BC2CPP_MRBC_RB' => '0' },
           File.join(out, 'bootstrap.log'), 'all', 'bc2cpp_runner_manifest')
manifest = JSON.parse(File.read(manifest_path))
mrbc = File.join(bootstrap, 'bc2cpp-runner/bin/mrbc')

generation = File.join(out, 'generation')
inputs = File.join(generation, 'inputs')
FileUtils.mkdir_p(inputs)
files = bake('tools/bc2cpp/legacy_cpp.rb').filter_map do |name, source|
  next if BC2CPPRunner::DEBUG_SOURCES.include?(name)
  path = File.join(inputs, "#{name}.rb")
  FileUtils.mkdir_p(File.dirname(path))
  File.write(path, source) unless File.file?(path) && File.binread(path) == source.b
  path
end
# SELF_CORE: mruby's own Ruby (mrblib/*.rb and the linked core gems' mrblib, in the interpreter's load order) is compiled
# with the compiler's sources, as a game build compiles it, so Array#each, Hash#each, Integer#times, Enumerable and the
# rest run as C++ instead of on the VM under every compiled caller. They come first, as the interpreter defines them.
# BC2CPP_SELF_CORE=0 compiles the compiler's sources alone (the small benchmark, scan caches warm: 22.9 s, against 17.9 s
# with core compiled; a cold first run is several times slower either way).
if ENV.fetch('BC2CPP_SELF_CORE', '1') != '0'
  files = core_compiled_mrblib_srcs(world, manifest.fetch('gems').map(&:first)) + files
end
env = {
  'BC2CPP_WORLD_ROOT' => world, 'BC2CPP_TREE_ROOT' => tree,
  'MRBC' => mrbc, 'BC2CPP_MRBC_RB' => '', 'BC2CPP_BUILD_NAME' => 'bc2cpp-self',
  'BC2CPP_BUILD_GEMS' => Shellwords.join(manifest.fetch('gems').map { |name, dir| "#{name}=#{dir}" }),
  'NATIVE_SRCS' => Shellwords.join(manifest.fetch('native')),
  'FOREIGN_RUBY_SRCS' => Shellwords.join(manifest.fetch('ruby')),
  # The general analysis lists may include alternative core implementations.
  # This manifest describes exactly what this runtime links, generated files too.
  'BC2CPP_LINKED_NATIVE_SRCS' => Shellwords.join(manifest.fetch('native')),
  'BC2CPP_LINKED_RUBY_SRCS' => Shellwords.join(manifest.fetch('ruby')),
  'OUT_DIR' => generation, 'OUT_SYMBOL' => 'bc2cpp_self', 'SKIP_UNSUPPORTED' => '1',
  'BC2CPP_SIG_DIRS' => '', 'BC2CPP_SELF_REGISTERING' => '1',
  'BC2CPP_SHARDS' => ENV.fetch('BC2CPP_SELF_SHARDS', '16'),
  'BC2CPP_SHARD_SPLIT_OWNERS' => '1',
  # Deep call chains (the compiler's own) exceed a shallow probe limit on nearly
  # every outermost probe, discarding the whole tree's memoization: on the
  # 370-file self input, depth 4 compiles each label ~46 times (242k probes),
  # while 16 compiles all methods in about half the time (98s vs 206s) with
  # 39% fewer allocations. 16 is far below the interpreter stack concern that
  # motivates the limit, and CRuby 4 + YJIT (which always runs self-generation)
  # nests 32 deep without trouble.
  'BC2CPP_PROBE_DEPTH' => ENV.fetch('BC2CPP_PROBE_DEPTH', '16'),
  'BC2CPP_PROFILE_TIMINGS' => '1', 'BC2CPP_CLASS_BODY_EMIT' => '0'
}
# These describe the caller's input program, not the compiler being built.
# In particular ONLY_OWNERS must not filter every compiler method out.
env, controls = Bc2cppSelfCompile.generation_environment(env)
# The generation runs without BC2CPP_AST_PRODUCER, so it parses with the producer that auto selection picks here.
controls = controls.merge('ast_producer' => NativeAstSource.available?('nfcxx') ? 'nfcxx' : 'clang')
# The input list itself, in order: the dependency digests below cover the files' contents, and a core file that the
# runtime links is a dependency whether or not it is compiled, so SELF_CORE alone would leave the fingerprint unchanged.
controls = controls.merge('sources' => files)
# Every tool source (ScanCache.tools_sources) is a dependency, not only the ones baked into the generator's input: the
# .yml data and the mrbc_rb sources the generator loads are read too.
dependencies = (files + manifest.fetch('native') + manifest.fetch('ruby') + manifest.fetch('headers') +
                ScanCache.tools_sources).uniq.sort
fingerprint = Bc2cppSelfCompile.generation_fingerprint(
  toolchain: Toolchain.versions, env: env, controls: controls, defines: manifest.fetch('defines'),
  dependencies: dependencies.map { |path| [path, Digest::SHA256.file(path).hexdigest] })
stamp = File.join(generation, 'fingerprint')
main = File.join(generation, 'bc2cpp_self_gen.cpp')
outputs = [main, File.join(generation, 'bc2cpp_self_decls.h'), File.join(generation, 'bc2cpp_self_entry.h')]
outputs.concat((1...Integer(env.fetch('BC2CPP_SHARDS'))).map { |i| File.join(generation, "bc2cpp_self_gen_shard#{i}.cpp") })
# GC_TUNING (compiled_gems.rb's GC_ENV), with the heaps sized for this generation: it ends with about 21 million live
# objects (11.7 M of 40 bytes, 4.0 M of 80, 5.3 M of 160), and from Ruby's default heap GC ran 250 times (40 of them
# major) for 60 s of a 289 s generation. Started at about its final size it ran 31 times (5 major) for 23 s of 251 s;
# the peak resident memory grows from 3.2 to 4.6 GB. The generated files are byte-identical, so the settings are no
# input of the fingerprint. A RUBY_GC_* the caller set wins.
gc_env = Bc2cppCompiledGemGeneration::GC_ENV.merge(
  'RUBY_GC_HEAP_0_INIT_SLOTS' => '16000000', 'RUBY_GC_HEAP_1_INIT_SLOTS' => '6000000',
  'RUBY_GC_HEAP_2_INIT_SLOTS' => '6000000', 'RUBY_GC_HEAP_3_INIT_SLOTS' => '600000',
  'RUBY_GC_HEAP_4_INIT_SLOTS' => '200000'
).reject { |key, _| ENV.key?(key) }
unless File.file?(stamp) && File.read(stamp) == fingerprint && outputs.all? { |path| File.size?(path) }
  warn "bc2cpp-self: compiling #{files.size} Ruby files with #{RUBY_DESCRIPTION}"
  File.write(File.join(generation, 'host.json'), JSON.pretty_generate(
    'ruby' => RUBY_DESCRIPTION, 'yjit' => RubyVM::YJIT.enabled?, 'sources' => files,
    'environment' => env, 'gc' => gc_env, 'fingerprint' => fingerprint))
  File.open(main, 'w') do |output|
    File.open(File.join(generation, 'generation.log'), 'w') do |log|
      ok = system(env.merge(gc_env), RbConfig.ruby, '--yjit', File.join(tree, 'tools/bc2cpp/legacy_cpp.rb'),
                  '--annotated', *files, out: output, err: log)
      abort "self code generation failed; see #{log.path}" unless ok
    end
  end
  File.write(stamp, fingerprint)
end

gem_dir = File.join(out, 'compiled-gem')
previous_units = Dir[File.join(gem_dir, 'src/bc2cpp_self_gen_shard*.cpp')]
count = Bc2cppSelfCompile.write_gem(generation, gem_dir)
warn "bc2cpp-self: building #{count} translated methods with #{compiler}"
target = File.join(out, 'runtime')
unless previous_units == Dir[File.join(gem_dir, 'src/bc2cpp_self_gen_shard*.cpp')]
  # ar replaces existing members but does not remove an old shard that vanished.
  FileUtils.rm_f(File.join(target, 'bc2cpp-self/lib/libmruby.a'))
end
build.call({ 'MRUBY_BUILD_DIR' => target, 'BC2CPP_RUNNER_SELF' => '1',
             'BC2CPP_RUNNER_SELF_GEM' => gem_dir, 'BC2CPP_RUNNER_MANIFEST' => nil,
             'MRBC' => mrbc, 'BC2CPP_MRBC_RB' => '0' }, File.join(out, 'build.log'), 'all',
           File.join(target, 'bc2cpp-self/lib/libmruby.flags.mak'))
executable = File.join(target, 'bc2cpp-self/bin/mruby')
# The image's inputs for scripts/bc2cpp's stale rule: what the generation fingerprint digests, the originals of the
# sources baked into the image as bytecode (some live in the world), and the files that say how the image is built.
index = Dir[File.join(target, '**/mruby-bc2cpp-sources/baked/index')].first or
  abort "bc2cpp self build: no baked source index under #{target}"
image_inputs = dependencies + Bc2cppSelfImage.baked_originals(index, tree: tree, world: world) +
               Dir[File.join(tree, 'host-libs/*/{mrbgem.rake,build_config.rb}')] +
               Dir[File.join(tree, 'tools/self_compile/*.rb')]
Bc2cppSelfImage.write_stamp(out, fingerprint: fingerprint, world: world, backend: common.fetch('NFCXX_BACKEND'),
                            cxx: compiler, mruby: executable, mrbc: mrbc, ruby: RUBY_DESCRIPTION,
                            inputs: Bc2cppSelfImage.input_records(image_inputs))
puts executable
