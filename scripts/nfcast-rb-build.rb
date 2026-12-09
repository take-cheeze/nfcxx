# frozen_string_literal: true
# Build nfcast-rb's host executable (lib/ast/rb; docs/notes/nfcast-rb.md): the IR interpreter linked with mrbbc's runtime,
# the same runtime objects a compiled program links (MrbbcRuntimeCache), exported (-rdynamic) so the interpreter finds the
# runtime's functions by name.
#   ruby scripts/nfcast-rb-build.rb [OUTPUT]     default build/nfcast-rb/nfcast-rb
# NFCAST_RB_UNHOSTED=1 builds it with the runtime without libuv (no host I/O, as tests/mrbbc/lower/run.sh builds programs).
require 'fileutils'
require 'shellwords'
require_relative '../bc2cpp/tools/script_world/mrbbc_build'

root = ScriptWorldMrbbcBuild::ROOT
out = File.expand_path(ARGV[0] || File.join(root, 'build/nfcast-rb/nfcast-rb'))
cap = ScriptWorldMrbbcBuild.method(:capture)
hosted = ENV['NFCAST_RB_UNHOSTED'] != '1'
uv = hosted ? Shellwords.split(cap.call('pkg-config', '--cflags', '--libs', 'libuv')) : []
onig_inc, onig_lib = cap.call(File.join(root, 'tests/mrbbc/runtime/onigmo.sh')).lines.map(&:chomp)
cc = ENV.fetch('CC', 'cc')
cxx = ENV.fetch('CXX', 'c++')
value = ENV.fetch('MRBBC_VALUE', '8')
abort 'nfcast-rb: MRBBC_VALUE must be 8' unless value == '8'
cflags = ['-std=c99', '-O2', "-DMRBBC_VALUE=#{value}", *(hosted ? ['-DMRBBC_LIBUV=1'] : []), *Shellwords.split(ENV.fetch('RT_CFLAGS', '')),
          "-I#{onig_inc}", *uv.grep(/\A-I/)]
objects = MrbbcRuntimeCache.runtime_objects(cc, cflags)
objects << MrbbcRuntimeCache.object(cc, 'mrbrt_uv.c', cflags) if hosted
src = File.join(root, 'lib/ast/rb')
FileUtils.mkdir_p(File.dirname(out))
# the repository's tools (pathb-qbe-emit, QBE) are the compiled tier's defaults
cap.call(cxx, '-std=c++17', '-O2', *Shellwords.split(ENV.fetch('NFCAST_RB_CXXFLAGS', '')), "-I#{src}",
         %(-DNFCAST_RB_ROOT="#{root}"),
         File.join(src, 'nfcast_rb.cpp'), File.join(src, 'nfcast_rb_main.cpp'), *objects, onig_lib, *uv, '-lm', '-ldl',
         '-rdynamic', '-o', "#{out}.tmp")
File.rename("#{out}.tmp", out)
puts out
