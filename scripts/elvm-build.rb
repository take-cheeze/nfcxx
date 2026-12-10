#!/usr/bin/env ruby
# Build a C or C++ program for ELVM (docs/notes/elvm.md): the Path B front end lowers it to IR (scripts/pathb-dump.rb),
# the ELVM runtime (lib/elvm/elvm_rt.c) is lowered the same way, and scripts/pathb-eir-emit.rb links both into one EIR
# file. With --elvm-target, ELVM's own elc translates the EIR to that back end (bf, ws, c, js, ...).
#
# Usage: scripts/elvm-build.rb [-std=...] [-Idir] [-Dmacro] [--print-exit] prog.cpp... -o prog.eir
#        scripts/elvm-build.rb ... --elvm-target bf -o prog.bf     (ELVM_ELC=path/to/elvm/out/elc)
#
# The runtime's IR is cached in build/elvm/elvm_rt.ir and rebuilt when lib/elvm/elvm_rt.c is newer.
# Exit status: that of the failing step (3 when the emitter refuses the program; the reason is on stderr).
require "fileutils"
require "rbconfig"
require "tmpdir"

ROOT = File.expand_path("..", __dir__)

def run!(cmd, out: nil)
  ok = if out
         File.open(out, "wb") { |f| system(*cmd, out: f) }
       else
         system(*cmd)
       end
  return if ok
  status = $?.exitstatus || 1
  File.delete(out) if out && File.exist?(out)
  exit status
end

front = []
emit = []
files = []
output = nil
target = nil
i = 0
while i < ARGV.length
  a = ARGV[i]
  case a
  when "-o" then output = ARGV[i += 1]
  when "--elvm-target" then target = ARGV[i += 1]
  when "--print-exit" then emit << a
  when "--stack-top" then emit << a << ARGV[i += 1]
  when /\A-(std=|I|D|U)/ then front << a
  when /\A-/ then abort "elvm-build: unknown option #{a}"
  else files << a
  end
  i += 1
end
abort "usage: scripts/elvm-build.rb [-std=...] [-Idir] [-Dname] [--print-exit] [--elvm-target T] prog.cpp... -o OUT" if files.empty? || !output

dump = File.join(ROOT, "scripts", "pathb-dump.rb")
emitter = File.join(ROOT, "scripts", "pathb-eir-emit.rb")
mrb = File.join(ROOT, "scripts", "mrb.rb")
cache = File.join(ROOT, "build", "elvm")
FileUtils.mkdir_p(cache)
rt_src = File.join(ROOT, "lib", "elvm", "elvm_rt.c")
rt_ir = File.join(cache, "elvm_rt.ir")
if !File.exist?(rt_ir) || File.mtime(rt_ir) < File.mtime(rt_src) || File.mtime(rt_ir) < File.mtime(__FILE__)
  tmp = "#{rt_ir}.#{$$}"
  run!([RbConfig.ruby, dump, "--ir", "-std=c11", rt_src], out: tmp)
  File.rename(tmp, rt_ir)
end

work = Dir.mktmpdir("elvm-build")
begin
  irs = files.each_with_index.map do |f, k|
    ir = File.join(work, "#{k}.ir")
    run!([RbConfig.ruby, dump, "--ir"] + front + [f], out: ir)
    ir
  end
  eir = target ? File.join(work, "prog.eir") : output
  run!([RbConfig.ruby, mrb, emitter] + emit + irs + [rt_ir], out: eir)
  if target
    elc = ENV["ELVM_ELC"].to_s
    abort "elvm-build: --elvm-target needs ELVM_ELC (ELVM's elc, built from github.com/shinh/elvm)" if elc.empty?
    run!([elc, "-#{target}", eir], out: output)
  end
ensure
  FileUtils.rm_rf(work)
end
