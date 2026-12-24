#!/usr/bin/env ruby
# frozen_string_literal: true

# MinGW-w64's gcc as the C compiler and linker of tests/pathb-cg/cross.sh amd64_win. The tests' C is written for a `long` of 8 bytes, as the IL's
# l is: here it is a long long.
#   win-cc.rb [-O1 ...] -o OUT FILE.c FILE.s ... [-lm -lstdc++]
require "fileutils"
require "tmpdir"

def llp64(text)
  text.lines.map do |l|
    next l if l.start_with?("#include")

    l.gsub(/\blong\b(?:\s+long\b|\s+double\b)?/) { |t| t == "long" ? "long long" : t }.gsub(/(%[-+ #0-9.]*)l([diuxX])/, '\1ll\2')
  end.join
end

out = nil
args = ARGV.dup
if (i = args.index("-o"))
  out = args.delete_at(i + 1)
  args.delete_at(i)
end
Dir.mktmpdir do |dir|
  args.map!.with_index do |a, k|
    next a unless a.end_with?(".c")

    File.join(dir, "f#{k}.c").tap { |f| File.write(f, llp64(File.read(a))) }
  end
  # (.exe is added to a name without it)
  ok = system("x86_64-w64-mingw32-gcc", "-static", "-D__USE_MINGW_ANSI_STDIO=1", "-o", File.join(dir, "out.exe"), *args)
  exit 1 unless ok
  FileUtils.mv(File.join(dir, "out.exe"), out)
end
