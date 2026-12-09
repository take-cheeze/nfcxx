#!/usr/bin/env ruby
# frozen_string_literal: true
# The scripts the wasm explorer's page runs itself (tools/wasm-explorer/inbrowser.js), built for the browser through mrbbc:
# scripts/llvm-to-pathb.rb and scripts/pathb-wasm-emit.rb, each lowered for wasm32 (bc2cpp --backend=mrbbc
# --mrbbc-pointer=4), written as C (scripts/pathb-c-emit.rb) and compiled with Emscripten together with the mrbbc runtime
# (tests/mrbbc/runtime: mrbrt.c, its host layer on POSIX calls mrbrt_posix.c, uv_driver.c) and Onigmo built with emcc.
# Each is a module like the front end's (scripts/setup-pathb.sh): build/mrbbc-wasm/NAME.js and NAME.wasm, a factory
# (createLlvmToPathb, createPathbWasmEmit), one instance per run, callMain, the in-memory file system. No mruby is involved
# (docs/notes/mrbbc-pathb.md, "WebAssembly").
#
#   bundle exec ruby scripts/setup-mrbbc-wasm.rb [OUTPUT_DIR]      (emcc on PATH: scripts/setup-emsdk.sh, then its env)
#
# A module whose stamp (NAME.stamp: the digest of its inputs and settings) matches is not built again. FORCE=1 builds anyway.
require 'fileutils'
require 'open3'
require 'rbconfig'
require 'shellwords'
require 'tmpdir'
require_relative 'nfcxx-mrbbc'
require_relative '../bc2cpp/tools/script_world/mrbbc_build'
require_relative '../bc2cpp/tools/script_world/mrbbc_runtime_cache'

ROOT = NfcxxMrbbc::ROOT
TARGETS = { 'llvm-to-pathb' => 'createLlvmToPathb', 'pathb-wasm-emit' => 'createPathbWasmEmit' }.freeze
VALUE = '8'   # a 64-bit Integer, as the scripts compute LEB128 encodings and masks with it
LINK_FLAGS = %w[-O2 -sMODULARIZE=1 -sINVOKE_RUN=0 -sEXIT_RUNTIME=1 -sALLOW_MEMORY_GROWTH=1 -sSTACK_SIZE=8MB
                -sFORCE_FILESYSTEM=1 -sENVIRONMENT=web,worker,node -sEXPORTED_RUNTIME_METHODS=callMain,FS,ENV].freeze

def run!(env = {}, *cmd)
  out, err, st = Open3.capture3(env, *cmd)
  abort "setup-mrbbc-wasm: #{cmd.first(3).join(' ')} failed:\n#{err}#{out[0, 2000]}" unless st.success?
  out
end

output = File.expand_path(ARGV.fetch(0, File.join(ROOT, 'build/mrbbc-wasm')))
emcc = ENV.fetch('EMCC', 'emcc')
emcc_version = begin
  Open3.capture2e(emcc, '--version')[0].lines.first.to_s.chomp
rescue SystemCallError
  abort 'setup-mrbbc-wasm: emcc is not on PATH (scripts/setup-emsdk.sh, then source build/emsdk/emsdk_env.sh)'
end
lower = ScriptWorldMrbbcBuild.lower
run!({}, File.join(ROOT, 'scripts/setup-mrbbc.sh')) unless File.executable?(lower)
onig_dir = File.join(ROOT, 'build/mrbbc-onigmo-wasm')
onig_inc, onig_lib = run!({ 'CC' => emcc, 'AR' => 'emar', 'RANLIB' => 'emranlib',
                            'MRBBC_ONIGMO_HOST' => 'wasm32-unknown-emscripten' },
                          File.join(ROOT, 'tests/mrbbc/runtime/onigmo.sh'), onig_dir).lines.map(&:chomp)
runtime = File.join(ROOT, 'tests/mrbbc/runtime')
rt_flags = ['-std=c99', '-O2', "-DMRBBC_VALUE=#{VALUE}", '-DMRBBC_LIBUV=1', "-I#{onig_inc}"]
# every file a build reads (a superset): the stamp's digest
inputs = lambda do |name|
  [File.join(ROOT, "scripts/#{name}.rb"), __FILE__, File.join(ROOT, 'scripts/pathb-c-emit.rb'), lower, onig_lib,
   *Dir[File.join(runtime, '*.{c,h,inc}')], *Dir[File.join(ROOT, 'tools/mrbbc/*.{cpp,hpp,inc}')],
   *Dir[File.join(ROOT, 'bc2cpp/tools/{bc2cpp,mrbc_rb}/**/*.rb')], File.join(ROOT, 'Gemfile.lock')]
    .map { |p| NfcxxMrbbc.stamp_name(p) }.sort.uniq
end
settings = ->(name) { ["mrbbc-wasm 1", "target #{name}", "value #{VALUE}", "emcc #{emcc_version}", *LINK_FLAGS] }

FileUtils.mkdir_p(output)
objects = nil
TARGETS.each do |name, factory|
  js = File.join(output, "#{name}.js")
  stamp = File.join(output, "#{name}.stamp")
  digest = NfcxxMrbbc.inputs_digest(settings.call(name), inputs.call(name))
  if ENV['FORCE'].to_s.empty? && File.file?(js) && File.file?(stamp) && File.read(stamp).chomp == digest
    puts js
    next
  end
  objects ||= begin
    [*MrbbcRuntimeCache.runtime_objects(emcc, rt_flags), MrbbcRuntimeCache.object(emcc, 'mrbrt_posix.c', rt_flags),
     MrbbcRuntimeCache.object(emcc, 'uv_driver.c', rt_flags)]
  rescue MrbbcRuntimeCache::Error => e
    abort "setup-mrbbc-wasm: #{e.message}"
  end
  Dir.mktmpdir(".#{name}-", output) do |dir|
    env = ENV.keys.grep(/\A(?:BC2CPP_|OUT_DIR\z|OUT_SYMBOL\z)/).to_h { |key| [key, nil] }
    env.merge!('BC2CPP_NO_MRBC' => '1', 'BC2CPP_WORLD_ROOT' => dir, 'OUT_DIR' => dir, 'OUT_SYMBOL' => 'program',
               'BC2CPP_MRBBC_LOWER' => lower)
    ir = File.join(dir, 'program.ir')
    File.binwrite(ir, run!(env, RbConfig.ruby, File.join(ROOT, 'bc2cpp/tools/bc2cpp/bc2cpp.rb'), '--backend=mrbbc',
                           "--mrbbc-value=#{VALUE}", '--mrbbc-pointer=4', File.join(ROOT, "scripts/#{name}.rb")))
    c = File.join(dir, 'program.c')
    File.binwrite(c, run!({}, File.join(ROOT, 'scripts/mrb.rb'), File.join(ROOT, 'scripts/pathb-c-emit.rb'), ir))
    obj = File.join(dir, 'program.o')
    run!({}, emcc, '-std=c99', '-O2', '-Wno-non-literal-null-conversion', "-DMRBBC_VALUE=#{VALUE}", "-I#{runtime}",
         '-c', '-o', obj, c)
    run!({}, emcc, *LINK_FLAGS, "-sEXPORT_NAME=#{factory}", '-o', File.join(dir, "#{name}.js"), obj, *objects, onig_lib,
         '-lm')
    %w[js wasm].each { |ext| File.rename(File.join(dir, "#{name}.#{ext}"), File.join(output, "#{name}.#{ext}")) }
  end
  File.write(stamp, "#{digest}\n")
  puts js
end
