#!/usr/bin/env ruby
# frozen_string_literal: true
# Build the Ruby engine that lib/poly (nfcpoly_rb.cpp) embeds into build/poly-rb/:
#   libnfcrb.so   the mrbbc runtime (tests/mrbbc/runtime, with Onigmo), nfcast-rb's interpreter and World (lib/ast/rb) and
#                 their C interface (lib/ast/rb/nfcast_rb_capi.h), built by the host's cc and c++
#   mrbbc_lower   the lowering of the compile step (tools/mrbbc); the other step is bc2cpp/tools/mrbc_rb, run by ruby
# A script is compiled when it is evaluated: mrbc_rb makes its mruby bytecode and mrbbc_lower its IR, which the World loads
# and interprets (docs/notes/nfcast-rb.md, "Several modules and run-time definitions"). The library carries the paths of
# both as its defaults ($NFCAST_RB_MRBC and $NFCAST_RB_LOWER override them at run time).
# The host program, built by nfcxx on either back end (or by g++), is linked with -L build/poly-rb -lnfcrb
# -Wl,-rpath,<that directory>, and compiled with -I tests/mrbbc/runtime/mruby_compat -I tests/mrbbc/runtime -I lib/ast/rb.
# One library serves both back ends: its C++ stays inside it, and the host only calls C (docs/notes/poly.md).
# Needs cc and c++ (CC, CXX), and ruby with the prism gem (1.9.0, the Gemfile's) to run mrbc_rb: installed, or in the
# Gemfile's bundle (the library then runs mrbc_rb with -rbundler/setup).
#   FORCE=1             rebuild even if the library is newer than its sources
#   POLY_RB_DIR=DIR     build into DIR instead of build/poly-rb
# Exit status: 0 built (or up to date); 1 the build failed.
require 'fileutils'
require 'open3'
require 'shellwords'
require_relative '../bc2cpp/tools/script_world/mrbbc_runtime_cache'

root = File.expand_path('..', __dir__)
out = File.expand_path(ENV.fetch('POLY_RB_DIR', File.join(root, 'build/poly-rb')))
lib = File.join(out, 'libnfcrb.so')
lower = File.join(out, 'mrbbc_lower')
cc = ENV.fetch('CC', 'cc')
cxx = ENV.fetch('CXX', 'c++')

def fail_with(msg)
  warn "setup-poly-rb: #{msg}"
  exit 1
end

inputs = [__FILE__, *Dir[File.join(root, 'tests/mrbbc/runtime/*.{c,h,inc}')], *Dir[File.join(root, 'lib/ast/rb/*.{cpp,hpp,h,inc}')],
          *Dir[File.join(root, 'tools/mrbbc/*.{cpp,hpp,inc}')]]
inputs.delete(File.join(root, 'lib/ast/rb/nfcast_rb_main.cpp'))
fresh = lambda do
  [lib, lower].all? { |f| File.file?(f) } &&
    inputs.all? { |f| File.mtime(f) < File.mtime(lib) && File.mtime(f) < File.mtime(lower) }
end
exit 0 if ENV['FORCE'].to_s.empty? && fresh.call

FileUtils.mkdir_p(out)
File.open(File.join(out, '.lock'), File::RDWR | File::CREAT, 0o644) do |lock|
  lock.flock(File::LOCK_EX)
  exit 0 if ENV['FORCE'].to_s.empty? && fresh.call

  run = lambda do |*cmd, env: {}|
    output, status = Open3.capture2e(env, *cmd)
    fail_with("#{cmd.first(3).join(' ')} ... failed:\n#{output.lines.last(30).join}") unless status.success?
    output
  end

  # Onigmo built position independent, for the shared library (the runtime's own build of it is not)
  onig_inc, onig_lib = run.call(File.join(root, 'tests/mrbbc/runtime/onigmo.sh'), File.join(out, 'onigmo'),
                                env: { 'CFLAGS' => '-O2 -fPIC' }).lines.map(&:chomp)
  # the runtime with the conservative collector: the host's C++ holds values in its locals across calls
  cflags = ['-std=c99', '-O2', '-fPIC', '-DMRBBC_VALUE=8', '-DMRBBC_GC_CONSERVATIVE=1', "-I#{onig_inc}"]
  begin
    objects = MrbbcRuntimeCache.runtime_objects(cc, cflags)
  rescue MrbbcRuntimeCache::Error => e
    fail_with(e.message)
  end
  src = File.join(root, 'lib/ast/rb')
  rt = File.join(root, 'tests/mrbbc/runtime')
  # mrbc_rb's command: this ruby, with Prism 1.9.0 as installed, or else through the bundle of the Gemfile (bundler-cache's
  # vendor/bundle on CI), so the host program need not run under bundle exec
  ruby = Shellwords.escape(RbConfig.ruby)
  mrbc_rb = Shellwords.escape(File.join(root, 'bc2cpp/tools/mrbc_rb/bin/mrbc_rb'))
  check = -> { system(RbConfig.ruby, '-e', "gem 'prism', '1.9.0'", out: File::NULL, err: File::NULL) }
  installed = defined?(Bundler) ? Bundler.with_unbundled_env(&check) : check.call
  gemfile = File.expand_path(ENV.fetch('BUNDLE_GEMFILE', File.join(root, 'Gemfile')))
  mrbc = if installed
           "env -u MRBC_FALLBACK #{ruby} #{mrbc_rb}"
         else
           "env -u MRBC_FALLBACK BUNDLE_GEMFILE=#{Shellwords.escape(gemfile)} #{ruby} -rbundler/setup #{mrbc_rb}"
         end
  # 8192 trampolines (nfcast_rb.cpp): every new snippet is a module, which takes about four; past them the process aborts.
  # -Bsymbolic: the library's references stay on its own definitions. A host program can hold another build of nfcast-rb
  # (nfcpoly's PHP links lib/ast/rb/nfcast_rb.cpp into the program, with -rdynamic), whose exported symbols would else
  # take the place of these, with other settings (MRBBC_VALUE, the conservative GC).
  run.call(cxx, '-std=c++17', '-O2', '-fPIC', '-shared', '-DMRBBC_VALUE=8', '-DMRBBC_GC_CONSERVATIVE=1', '-DNFCAST_RB_TRAMPOLINES=8192',
           "-DNFCAST_RB_DEFAULT_MRBC=#{mrbc.inspect}", "-DNFCAST_RB_DEFAULT_LOWER=#{lower.inspect}",
           "-DNFCAST_RB_ROOT=#{root.inspect}",  # where the World's compiled tier finds its emitter and QBE
           "-I#{src}", "-I#{rt}", "-I#{onig_inc}",
           File.join(src, 'nfcast_rb.cpp'), File.join(src, 'nfcast_rb_world.cpp'), File.join(src, 'nfcast_rb_capi.cpp'),
           *objects, onig_lib, '-lm', '-ldl', '-Wl,-soname,libnfcrb.so', '-Wl,-Bsymbolic', '-o', "#{lib}.tmp")
  mrbbc = File.join(root, 'tools/mrbbc')
  run.call(cxx, '-std=c++17', '-O1', "-I#{mrbbc}", File.join(mrbbc, 'mrb_rite.cpp'), File.join(mrbbc, 'mrb_lower.cpp'),
           File.join(mrbbc, 'mrbbc_lower_main.cpp'), '-o', "#{lower}.tmp")
  File.rename("#{lib}.tmp", lib)
  File.rename("#{lower}.tmp", lower)
end
warn "setup-poly-rb: built #{lib}"
