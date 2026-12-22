#!/usr/bin/env ruby
# frozen_string_literal: true

# The libraries a static C++ link of the gcc backend (-static, -static-pie, -static-libstdc++, -static-libgcc) takes in place of
# the system's. Prints the directory, build/static-link, and writes in it, when stale (scripts/nfcxx-linkargs.rb adds -L of the
# subdirectories a link needs: eccp's links name -lstdc++ and -lgcc_s themselves, and only the .a is found there):
#   libgcc/libgcc_s.a         GCC ships none (the unwinder is libgcc_eh.a there): a linker script
#   libstdc++/libstdc++.a     the system's, with the symbols that EDG's runtime (build/edg/lib/libC.a) and the EH shim (build/ehshim) also
#                 define made weak. A dynamic link lets theirs take precedence over libstdc++.so's; a static link of two strong
#                 definitions is an error instead. Weakening libstdc++'s copy, not passing --allow-multiple-definition,
#                 keeps a program's own duplicate definitions an error.
# NFCXX_CC names the C compiler (default gcc), NFCXX_EHSHIM_DIR the shim's directory (scripts/ehshim.rb).

require "fileutils"
require "open3"

root = File.expand_path("..", __dir__)
out = "#{root}/build/static-link"
cc = ENV.fetch("NFCXX_CC", "gcc")

def run(*cmd)
  stdout, stderr, status = Open3.capture3(*cmd) # nm notes each member without symbols
  abort "#{stderr}static-libs: #{cmd.first} failed" unless status.success?
  stdout
end

# the names with a strong definition in the files
def strong(files)
  run("nm", "-g", "--defined-only", *files).lines.filter_map { |l| l.split[2] if l =~ /\A\h+ [TDBRGS] / }.uniq
end

# Written under a name of its own and renamed, so that a concurrent link never reads half a file.
def replace(path)
  tmp = "#{path}.#{Process.pid}"
  yield tmp
  File.rename(tmp, path)
end

system_lib = run(cc, "-print-file-name=libstdc++.a").chomp
abort "static-libs: #{cc} has no libstdc++.a" unless File.absolute_path?(system_lib) && File.file?(system_lib)
ours = ["#{root}/build/edg/lib/libC.a", *Dir["#{ENV.fetch("NFCXX_EHSHIM_DIR", "#{root}/build/ehshim")}/*.o"].sort.select { |f| File.size?(f) }]
inputs = [system_lib, *ours, __FILE__]

FileUtils.mkdir_p(["#{out}/libgcc", "#{out}/libstdc++"])
gcc_s = "#{out}/libgcc/libgcc_s.a"
replace(gcc_s) { |tmp| File.write(tmp, "INPUT ( -lgcc_eh )\n") } unless File.file?(gcc_s)

lib = "#{out}/libstdc++/libstdc++.a"
stamp = "#{lib}.inputs"
want = inputs.map { |f| "#{f} #{File.size(f)} #{File.mtime(f).to_r}\n" }.join
unless File.file?(lib) && File.file?(stamp) && File.read(stamp) == want
  both = strong(ours) & strong([system_lib])
  replace("#{out}/weaken") { |tmp| File.write(tmp, both.map { |s| "#{s}\n" }.join) }
  replace(lib) { |tmp| run("objcopy", "--weaken-symbols=#{out}/weaken", system_lib, tmp) }
  replace(stamp) { |tmp| File.write(tmp, want) }
end
puts out
