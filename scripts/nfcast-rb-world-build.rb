# frozen_string_literal: true
# Build a host of nfcast-rb's World (lib/ast/rb/nfcast_rb_world.hpp; docs/notes/nfcast-rb.md, "Several modules and run-time
# definitions"): the host's C++ sources, the interpreter and the World, linked with mrbbc's runtime (the objects
# MrbbcRuntimeCache builds, without libuv) and exported (-rdynamic) so the interpreter finds the runtime's functions by name.
# The host may use the mruby compatibility layer (tests/mrbbc/runtime/mruby_compat, on the include path). The runtime is
# built with the conservative collector too (MRBBC_GC_CONSERVATIVE): a host's C++ holds values in its locals across calls.
#   ruby scripts/nfcast-rb-world-build.rb OUTPUT HOST.cpp...
require 'fileutils'
require 'shellwords'
require_relative '../bc2cpp/tools/script_world/mrbbc_build'
require_relative 'nfcast-rb-build'

module NfcastRbWorldBuild
  module_function

  ROOT = ScriptWorldMrbbcBuild::ROOT

  def build(out, hosts)
    out = File.expand_path(out)
    cap = ScriptWorldMrbbcBuild.method(:capture)
    cc = ENV.fetch('CC', 'cc')
    cxx = ENV.fetch('CXX', 'c++')
    onig_inc, onig_lib = cap.call(File.join(ROOT, 'tests/mrbbc/runtime/naraku.sh')).lines.map(&:chomp)
    cflags = ['-std=c99', '-O2', '-DMRBBC_VALUE=8', '-DMRBBC_GC_CONSERVATIVE=1', "-I#{onig_inc}"]
    objects = MrbbcRuntimeCache.runtime_objects(cc, cflags)
    NfcastRbBuild.build_assembler(cap)
    src = File.join(ROOT, 'lib/ast/rb')
    runtime = File.join(ROOT, 'tests/mrbbc/runtime')
    FileUtils.mkdir_p(File.dirname(out))
    cap.call(cxx, '-std=c++17', '-O2', '-foptimize-sibling-calls', '-DMRBBC_VALUE=8', '-DMRBBC_GC_CONSERVATIVE=1',
             "-I#{src}", "-I#{runtime}", "-I#{File.join(runtime, 'mruby_compat')}", "-I#{onig_inc}",
             %(-DNFCAST_RB_ROOT="#{ROOT}"),  # where the World's compiled tier finds its emitter and QBE
             *hosts.map { |h| File.expand_path(h) }, File.join(src, 'nfcast_rb.cpp'), File.join(src, 'nfcast_rb_world.cpp'),
             *objects, onig_lib, '-lm', '-ldl', '-rdynamic', '-o', "#{out}.tmp")
    File.rename("#{out}.tmp", out)
    out
  end
end

if $PROGRAM_NAME == __FILE__
  abort 'usage: nfcast-rb-world-build.rb OUTPUT HOST.cpp...' if ARGV.size < 2
  puts NfcastRbWorldBuild.build(ARGV[0], ARGV[1..])
end
