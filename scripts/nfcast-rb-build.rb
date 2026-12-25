# frozen_string_literal: true
# Build nfcast-rb's host executable (lib/ast/rb; docs/notes/nfcast-rb.md): the IR interpreter linked with mrbbc's runtime,
# the same runtime objects a compiled program links (MrbbcRuntimeCache), exported (-rdynamic) so the interpreter finds the
# runtime's functions by name.
#   ruby scripts/nfcast-rb-build.rb [OUTPUT]     default build/nfcast-rb/nfcast-rb
#   ruby scripts/nfcast-rb-build.rb --cached OUTPUT   a copy of a build kept in build/nfcast-rb (rebuilt when its stamp is not
#                                                   up to date; for the suites that build the host each run)
# NFCAST_RB_UNHOSTED=1 builds it with the runtime without libuv (no host I/O, as tests/mrbbc/lower/run.sh builds programs).
# The build writes OUTPUT.stamp beside it (scripts/nfcxx-mrbbc.rb's stamp: the files the build read and a digest of their
# contents and of the build's settings); scripts/mrbbc-run.rb runs the default host only when NfcastRbBuild.up_to_date?.
require 'fileutils'
require 'shellwords'
require_relative '../bc2cpp/tools/script_world/mrbbc_build'
require_relative 'nfcxx-mrbbc'

module NfcastRbBuild
  module_function

  ROOT = ScriptWorldMrbbcBuild::ROOT
  DEFAULT = File.join(ROOT, 'build/nfcast-rb/nfcast-rb')

  def hosted? = ENV['NFCAST_RB_UNHOSTED'] != '1'
  def cc = ENV.fetch('CC', 'cc')
  def cxx = ENV.fetch('CXX', 'c++')

  def tool_version(tool)
    IO.popen([tool, '--version'], err: File::NULL, &:gets).to_s.chomp
  rescue SystemCallError
    ''
  end

  # what the build depends on besides its input files
  def settings
    ["nfcast-rb host 1", "hosted #{hosted?}", "value #{ENV.fetch('MRBBC_VALUE', '8')}", "cc #{cc}",
     "cc-version #{tool_version(cc)}", "cxx #{cxx}", "cxx-version #{tool_version(cxx)}",
     "rt-cflags #{ENV.fetch('RT_CFLAGS', '')}", "cxxflags #{ENV.fetch('NFCAST_RB_CXXFLAGS', '')}",
     "naraku #{ENV.fetch('MRBBC_NARAKU_DIR', '')}", "root #{ROOT}",
     "host-backend #{MrbbcRuntimeCache.host_backend}"]
  end

  # OUT is built, and its stamp's digest is that of the current settings and inputs (it refreshes OUT's time when only the
  # inputs' times moved)
  def up_to_date?(out = DEFAULT) = NfcxxMrbbc.up_to_date!(out, settings)

  # its compiled tier's code generator, and its assembler on the hosts it assembles for (nfcast_rb_tier.inc: cc without it)
  def build_assembler(cap)
    PathbCg.path
    cap.call('ruby', File.join(ROOT, 'scripts/qbe-as.rb'), '--quiet') if RUBY_PLATFORM.start_with?('x86_64-linux', 'aarch64-linux')
  end

  def build(out = DEFAULT)
    out = File.expand_path(out)
    cap = ScriptWorldMrbbcBuild.method(:capture)
    uv = hosted? ? MrbbcRuntimeCache.host_libraries(cap) : []
    onig_inc, onig_lib = cap.call(File.join(ROOT, 'tests/mrbbc/runtime/naraku.sh')).lines.map(&:chomp)
    value = ENV.fetch('MRBBC_VALUE', '8')
    abort 'nfcast-rb: MRBBC_VALUE must be 8' unless value == '8'
    cflags = ['-std=c99', '-O2', "-DMRBBC_VALUE=#{value}", *(hosted? ? ['-DMRBBC_LIBUV=1'] : []),
              *Shellwords.split(ENV.fetch('RT_CFLAGS', '')), "-I#{onig_inc}", *uv.grep(/\A-I/)]
    objects = MrbbcRuntimeCache.runtime_objects(cc, cflags)
    objects.concat(MrbbcRuntimeCache.host_objects(cc, cflags)) if hosted?
    build_assembler(cap)
    src = File.join(ROOT, 'lib/ast/rb')
    FileUtils.mkdir_p(File.dirname(out))
    sources = [File.join(src, 'nfcast_rb.cpp'), File.join(src, 'nfcast_rb_main.cpp'), ScriptWorldMrbbcBuild::JSON_HOST]
    # the repository's tools (pathb-qbe-emit, QBE) are the compiled tier's defaults
    cap.call(cxx, '-std=c++17', '-O2', *Shellwords.split(ENV.fetch('NFCAST_RB_CXXFLAGS', '')),
             '-foptimize-sibling-calls', # the interpreter's statements tail-call each other (nfcast_rb.cpp, Stmt)
             "-I#{src}",
             %(-DNFCAST_RB_ROOT="#{ROOT}"), *sources, *objects, onig_lib, *uv, '-lm', '-ldl', '-rdynamic',
             '-o', "#{out}.tmp")
    File.rename("#{out}.tmp", out)
    runtime = File.join(ROOT, 'tests/mrbbc/runtime')
    c_files = ['mrbrt.c', *MrbbcRuntimeCache::GEM_PARTS.values].map { |c| File.join(runtime, c) }
    c_files += MrbbcRuntimeCache.host_sources if hosted?
    inputs = [*sources, *MrbbcRuntimeCache.includes(ScriptWorldMrbbcBuild::JSON_HOST, false), *Dir[File.join(src, '*.{hpp,inc}')], *Dir[File.join(ROOT, 'tools/qbe-as/*.{cpp,h}')],
              *ScriptWorldMrbbcBuild.c_dependencies(cc, [*cflags, "-I#{runtime}"], c_files), onig_lib,
              __FILE__, File.join(ROOT, 'bc2cpp/tools/script_world/mrbbc_build.rb'),
              File.join(ROOT, 'bc2cpp/tools/script_world/mrbbc_runtime_cache.rb')]
    NfcxxMrbbc.write_stamp(out, settings, inputs.map { |p| NfcxxMrbbc.stamp_name(p) }.uniq)
    out
  end

  # The build of OUT through a kept build (--cached): build/nfcast-rb/cached-(hosted|unhosted)/nfcast-rb, rebuilt only when
  # its stamp is not up to date (the same check as up_to_date?), then copied to OUT with its stamp. The suites build the host
  # into their own work directories several times a CI job (each build ~25 s); the copy is the same executable.
  def cached(out)
    kept = File.join(ROOT, 'build/nfcast-rb', hosted? ? 'cached-hosted' : 'cached-unhosted', 'nfcast-rb')
    unless up_to_date?(kept)
      FileUtils.mkdir_p(File.dirname(kept))
      tmp = "#{kept}.#{Process.pid}"
      begin
        build(tmp)
        # the executable first: a stamp read in between belongs to the old one, whose digest no longer matches
        File.rename(tmp, kept)
        File.rename(NfcxxMrbbc.stamp_path(tmp), NfcxxMrbbc.stamp_path(kept))
      ensure
        FileUtils.rm_f([tmp, NfcxxMrbbc.stamp_path(tmp)])
      end
    end
    out = File.expand_path(out)
    FileUtils.mkdir_p(File.dirname(out))
    FileUtils.cp(kept, out)
    FileUtils.cp(NfcxxMrbbc.stamp_path(kept), NfcxxMrbbc.stamp_path(out))
    out
  end
end

if $PROGRAM_NAME == __FILE__
  if ARGV.first == '--cached'
    abort 'usage: nfcast-rb-build.rb [--cached] [OUTPUT]' unless ARGV.size == 2
    puts NfcastRbBuild.cached(ARGV[1])
  else
    puts NfcastRbBuild.build(ARGV[0] || NfcastRbBuild::DEFAULT)
  end
end
