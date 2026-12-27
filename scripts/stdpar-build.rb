#!/usr/bin/env ruby
# Build a C++17 source whose std::execution::par_unseq algorithms run on an NVIDIA GPU (lib/stdpar, docs/notes/stdpar.md).
#
#   scripts/stdpar-build.rb [-I dir] [-D mac] [-std=c++17] [-O<n>] [--sm=75] [--keep-ir] [-c] prog.cpp [a.o b.o -L... -l...] -o prog
#
# A device pass compiles prog.cpp with -D__NFCXX_STDPAR_DEVICE__ through the Path B front end; every instance of the kernel
# template that the algorithms name is a kernel, lowered to PTX (tools/pathb-ptx-emit). The host pass compiles prog.cpp with nfcxx,
# and a generated file registers the PTX, which the driver compiles when the program first launches. No CUDA SDK is needed.
# Exit status 3 when the emitter refuses a kernel (the reason is on stderr).
require "fileutils"
require "tmpdir"

ROOT = File.expand_path("..", __dir__)
HEADER = File.join(ROOT, "lib/stdpar/nfcxx_stdpar.hpp")

# The C library's math functions that have a device instruction with the same result: the host code calls them by these names.
MATH = %w[sqrt fabs floor ceil trunc rint fma fmin fmax sqrtf fabsf floorf ceilf truncf rintf fmaf fminf fmaxf].freeze

def run(env, *argv, out: nil)
  opts = out ? { out: out } : {}
  return if system(env, *argv, **opts)

  warn "stdpar-build: failed: #{argv.first(3).join(" ")} ..."
  exit($?.exitstatus || 1)
end

front = []   # what both passes see
link = []
src = nil
out = nil
opt = "-O2"
std = "-std=c++17"
sm = ENV["NFCXX_SM"].to_s.empty? ? "75" : ENV["NFCXX_SM"]
compile_only = keep = false
args = ARGV.dup
until args.empty?
  a = args.shift
  case a
  when "-o" then out = args.shift
  when "-c" then compile_only = true
  when "--keep-ir" then keep = true
  when /\A--sm=(\d+)\z/ then sm = $1
  when /\A-std=/ then std = a
  when /\A-O/ then opt = a
  when "-I", "-D", "-U", "-isystem" then front << a << args.shift
  when /\A-(I|D|U)/ then front << a
  when "-L", "-l" then link << a << args.shift
  when /\.(cpp|cc|cxx|C)\z/
    abort "stdpar-build: one source file at a time (link the objects of -c)" if src
    src = a
  else link << a
  end
end
abort "usage: scripts/stdpar-build.rb [-I dir] [-D mac] [-c] prog.cpp -o prog" unless src && out

work = keep ? "#{out}.stdpar" : Dir.mktmpdir("stdpar")
FileUtils.mkdir_p(work)
at_exit { FileUtils.rm_rf(work) unless keep }
ruby = ENV["RUBY"].to_s.empty? ? "ruby" : ENV["RUBY"]
ir = File.join(work, "device.ir")

# the device pass: exceptions stay on (the library's headers use them) and are stripped from the IR
run({ "NFCXX_IR_DEVICE" => "1", "NFCXX_IR_RESTRICT" => "1" }, ruby, "#{ROOT}/scripts/pathb-dump.rb", "--ir", std,
    "-D__NFCXX_STDPAR_DEVICE__", "-include", HEADER, *front, src, out: ir)

kernels = File.foreach(ir).filter_map { |l| l[/\A\(function "([^"]*__nfcxx_range_kernel[^"]*)"/, 1] }
ptx = ""
unless kernels.empty?
  roots = File.join(work, "kernels")
  File.write(roots, kernels.map { |k| "#{k}\n" }.join)
  run({}, ruby, "#{ROOT}/scripts/pathb-ir-opt.rb", "--strip-eh", "--inline", "--sroa", "--device-module", "--unswitch",
      "--runtime-unroll", "--kernel-roots=#{roots}", ir, out: "#{ir}.opt")

  # A host file's IR also holds the host's own code and data: keep the types, the functions the kernels reach, and the constant
  # globals those name. A kernel that names any other global would read its own copy of it, not the program's: refused.
  forms = File.read("#{ir}.opt").split(/^(?=\()/)
  functions = {}
  globals = {}
  forms.each do |f|
    if (n = f[/\A\(function "([^"]*)"/, 1]) then functions[n] = f
    elsif (n = f[/\A\(global "([^"]*)"/, 1]) then globals[n] = f
    end
  end
  reached = {}
  todo = kernels.dup
  until todo.empty?
    n = todo.pop
    f = functions[n] || globals[n]
    next if reached[n] || !f

    reached[n] = true
    f.scan(/[&$@]"([^"]+)"/) { |m| todo << m[0] }
  end
  # What the host's code does with them is read from the IR as the front end wrote it (the passes dropped that code): the globals
  # a store names directly (a type holds none of @ $ %, so the match cannot run into another instruction), and every one named
  stored = {}
  refs = {}   # function or global => the names it refers to
  File.foreach(ir, "\n(") do |f|
    f.scan(/\(store (?:\w+|\([^@$%]*?\)) @"([^"]+)"/) { |m| stored[m[0]] = true }
    name = f[/\A\(?(?:function|global) "([^"]*)"/, 1]
    refs[name] = f.scan(/[&@]"([^"]+)"/).flatten.uniq if name
  end
  device = {}
  todo = kernels.dup
  until todo.empty?
    n = todo.pop
    next if device[n] || !refs[n]

    device[n] = true
    todo.concat(refs[n])
  end
  named = {}   # by the host's code alone
  refs.each { |n, r| r.each { |m| named[m] = true unless m == n } unless device[n] }
  globals.each_key do |n|
    next unless reached[n]

    constant = globals[n].match?(/\A\(global "[^"]*" (\(array \d+ )*\(const /)
    # a const object with zeros that code outside the kernels names may be one that a constructor fills at run time
    filled = globals[n].include?("(zero ") && named[n]
    next if constant && !stored[n] && !filled

    warn "stdpar-build: refused: a par_unseq loop reaches the host variable #{n}: its kernel would have its own copy. " \
         "Capture the value, or a pointer to it, in the functor."
    exit 3
  end
  kept = forms.select do |f|
    f.start_with?("(abi-type ", "(ir-module ") || reached[f[/\A\((?:function|global) "([^"]*)"/, 1]]
  end
  text = kept.join
  MATH.each { |m| text.gsub!(%(&"#{m}"), %(&"__nfcxx_#{m}")) unless functions[m] }
  File.write("#{ir}.device", text)

  emit = "#{ROOT}/build/pathb-ptx-emit"
  run({}, "ninja", "-C", "#{ROOT}/tools/pathb-ptx-emit", out: File.join(work, "ninja.log"))
  ptx_file = File.join(work, "device.ptx")
  unless system(emit, "--emit", "--sm=#{sm}", "--f2i=convert", "--int=gpu", *kernels.map { |k| "--kernel=#{k}" }, "#{ir}.device",
                out: ptx_file)
    exit($?.exitstatus || 1)
  end
  ptx = File.read(ptx_file)
end

reg = File.join(work, "image.cpp")
File.open(reg, "w") do |f|
  f.puts %(#include "#{ROOT}/lib/stdpar/nfcxx_stdpar_new.hpp")
  unless kernels.empty?
    f.puts "namespace {"
    f.puts "const char ptx[] = {#{(ptx.bytes << 0).each_slice(40).map { |s| s.join(",") }.join(",\n")}};"
    f.puts "const char *const names[] = {#{kernels.map { |k| "\"#{k}\"" }.join(", ")}};"
    f.puts "nfcxx_stdpar::image image = {ptx, names, #{kernels.size}, nullptr, nullptr};"
    f.puts "nfcxx_stdpar::image_registrar registrar(&image);"
    f.puts "}"
  end
end

nfcxx = "#{ROOT}/nfcxx"
host = File.join(work, "host.o")
regobj = File.join(work, "image.o")
run({}, nfcxx, std, opt, "-include", HEADER, *front, "-c", src, "-o", host)
run({}, nfcxx, std, "-O1", "-c", reg, "-o", regobj)
if compile_only
  run({}, "ld", "-r", host, regobj, "-o", out)
else
  run({}, nfcxx, host, regobj, *link, "-ldl", "-o", out)
end
