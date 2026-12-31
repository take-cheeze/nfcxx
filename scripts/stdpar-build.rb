#!/usr/bin/env ruby
# Build a C++17 source whose std::execution::par_unseq algorithms run on an NVIDIA GPU (lib/stdpar, docs/notes/stdpar.md).
#
#   scripts/stdpar-build.rb [-I dir] [-D mac] [-std=c++17] [-O<n>] [--sm=75] [--target=cpu|hexagon] [--keep-ir] [-c] prog.cpp [a.o b.o -L... -l...] -o prog
#
# A device pass compiles prog.cpp with -D__NFCXX_STDPAR_DEVICE__ through the Path B front end; every instance of the kernel
# template that the algorithms name is a kernel, lowered to PTX (tools/pathb-ptx-emit). The host pass compiles prog.cpp with nfcxx,
# and a generated file registers the PTX, which the driver compiles when the program first launches. No CUDA SDK is needed.
# Exit status 3 when the emitter refuses a kernel (the reason is on stderr).
#
# --target=cpu or hexagon (or NFCXX_STDPAR_TARGET): the kernels run on this processor, or on a Hexagon DSP through the Hexagon
# worker, as CUDA source does with NFCXX_CUDA_TARGET (docs/notes/cuda-cpu.md). Their image is C from tools/pathb-c-emit, and the
# program is linked with build/libnfcxx_cudart_cpu.so. Every object of a program is built for the same target.
#
# --image-source=FILE.cpp also writes the generated file that registers the kernels' image, for a host side that another compiler
# builds on another machine (the board of a DSP, docs/notes/stdpar.md): it includes "nfcxx_stdpar_new.hpp" from lib/stdpar.
require "fileutils"
require "rbconfig"
require "tmpdir"

ROOT = File.expand_path("..", __dir__)
HEADER = File.join(ROOT, "lib/stdpar/nfcxx_stdpar.hpp")

# The C library's math functions that have a device instruction with the same result: the host code calls them by these names.
MATH = %w[sqrt fabs floor ceil trunc rint fma fmin fmax sqrtf fabsf floorf ceilf truncf rintf fmaf fminf fmaxf].freeze
# and what a processor's C library has besides (lib/cuda/cpu/nfcxx_kernel.h), for --target=cpu and hexagon
CPU_MATH = %w[exp exp2 expm1 log log2 log10 log1p sin cos tan asin acos atan sinh cosh tanh cbrt erf erfc round pow atan2 hypot fmod copysign
              expf logf log2f sinf cosf tanf asinf acosf atanf sinhf coshf tanhf exp2f expm1f log10f log1pf cbrtf erff erfcf roundf powf atan2f hypotf fmodf copysignf].freeze

# A loop body is a functor the kernel holds: every call that takes its address and stays a call keeps it in memory, and each
# member is loaded from there at every use. So the kernels' callees are inlined whatever their size.
INLINE_ALL = ["--max-callee=100000", "--max-growth=100"].freeze

def run(env, *argv, out: nil)
  opts = out ? { out: out } : {}
  return if system(env, *argv, **opts)

  warn "stdpar-build: failed: #{argv.first(3).join(" ")} ..."
  exit($?.exitstatus || 1)
end

# A pass that was killed (the out-of-memory killer) says nothing about the code: falling back would leave an object that runs
# the loop on the host for good. The build fails instead.
def pass_ok(*argv, **opts)
  ok = system(*argv, **opts)
  return ok unless [Signal.list["KILL"], Signal.list["TERM"], Signal.list["INT"]].include?($?.termsig)

  warn "stdpar-build: a device pass was killed (out of memory?)"
  exit 1
end

# The names a function or global refers to. Locals are written like globals, so the function's own shadow them.
def names_in(form)
  own = form.scan(/\((?:slot|param %\d+) "([^"]+)"/).flatten.to_h { |n| [n, true] }
  form.scan(/[&$@]"([^"]+)"/).flatten.uniq.reject { |n| own[n] }
end

# The functions and constant globals each of `roots` reaches: name => true.
def reach(refs, roots)
  seen = {}
  todo = roots.dup
  until todo.empty?
    n = todo.pop
    next if seen[n] || !refs[n]

    seen[n] = true
    todo.concat(refs[n])
  end
  seen
end

# A refused kernel: the build fails, or (--fallback) the kernel is left out, so that its loop runs on the host.
def refuse(why, fallback)
  warn "stdpar-build: #{fallback ? "on the host" : "refused"}: #{why}"
  exit 3 unless fallback
end

CPU_DIR = File.join(ROOT, "lib/cuda/cpu")

# ---- where a loop body has pointers (a DSP's launch looks at them: lib/cuda/cpu/runtime.cpp)
#
# The IR's types have no members, but its code names them: a member is taken as an offset from a pointer to its struct with the
# member's type, the first one as a load, a store or a cast of that pointer. Every function that names the struct is read (the
# closure's copy constructor names every capture), so the members found are at least those the kernel's code can load.

# A type of the IR as nested arrays, without its const marks. `at` is where it starts in `text`; returns it and where it ends.
def ir_type(text, at)
  if text[at] != "("
    stop = text.index(/[\s()]/, at) || text.size
    return [text[at...stop], stop]
  end
  items = []
  at += 1
  loop do
    at += 1 while text[at] == " "
    break if text[at] == ")" || at >= text.size
    item, at = text[at] == "\"" ? [text[at..text.index("\"", at + 1)], text.index("\"", at + 1) + 1] : ir_type(text, at)
    items << item
  end
  [items[0] == "const" ? items[1] : items, at + 1]
end

def ir_pointee(type) = type.is_a?(Array) && type[0] == "ptr" ? type[1] : nil
def ir_struct(type) = type.is_a?(Array) && type[0] == "struct" ? type[1][1..-2] : nil

# The members that `function` shows: members[struct][offset] << type. A pointer to a struct that a call passes as a pointer to
# another one (a member function of the first member) is such a use too: signature.call(name) has a function's parameter types.
def ir_members(function, members, signature)
  types = {}
  note = lambda do |base, offset, type|
    s = ir_struct(ir_pointee(types[base]))
    (members[s][offset] ||= []) << type if s && type && ir_struct(type) != s && !members[s][offset]&.include?(type)
  end
  function.each_line do |line|
    line.scan(/\(param (%\d+) "[^"]*" /) { types[$1] = ir_type(line, $~.end(0))[0] } if line.include?("(params ")
    if (m = line.match(/\A\s*\(let (%\d+) /))
      type, stop = ir_type(line, m.end(0))
      types[m[1]] = type
      expr = line[stop..].strip
      if (o = expr.match(/\A\(offset (%\d+) (\d+)\)/)) then note.call(o[1], o[2].to_i, ir_pointee(type))
      elsif (c = expr.match(/\A\(bitcast .* (%\d+)\)\)\s*\z/)) then note.call(c[1], 0, ir_pointee(type))
      elsif expr.start_with?("(load ")
        loaded, at = ir_type(expr, 6)
        b = expr[at..][/\A\s*(%\d+)\)/, 1]
        note.call(b, 0, loaded) if b
      end
    elsif (m = line.match(/\A\s*\(store /))
      stored, at = ir_type(line, m.end(0))
      b = line[at..][/\A\s*(%\d+) /, 1]
      note.call(b, 0, stored) if b
    end
    line.scan(/\(call /) do
      _, at = ir_type(line, $~.end(0))
      at += 1 while line[at] == " "
      next unless (callee = line[at..][/\A&"([^"]+)"/, 1])

      at += callee.size + 3
      params = signature.call(callee)
      params.each do |param|
        at += 1 while line[at] == " "
        break if line[at] == ")" || at >= line.size
        arg, at = ir_type(line, at)
        note.call(arg, 0, ir_pointee(param)) if arg.is_a?(String) && arg.start_with?("%")
      end
    end
  end
end

# The offsets of the 8-byte words of `struct` that are pointers.
def ir_pointer_words(struct, members, sizes, inside = {})
  return [] if inside[struct]

  inside = inside.merge(struct => true)
  words = []
  members[struct].each do |offset, types|
    types.each do |type|
      count = 1
      count, type = type[1].to_i, type[2] if type.is_a?(Array) && type[0] == "array"
      step = ir_pointee(type) ? 8 : sizes[ir_struct(type)].to_i
      [count, 64].min.times do |i|
        at = offset + i * step
        if ir_pointee(type) then words << at
        elsif ir_struct(type) then words.concat(ir_pointer_words(ir_struct(type), members, sizes, inside).map { |w| at + w })
        end
      end
    end
  end
  words
end

# For each kernel the pointer words of its loop body, or nil where the IR shows nothing of the body's struct.
def kernel_pointer_words(text_of, other, kernels)
  sizes = other.join.scan(/\(abi-type "([^"]+)" (\d+) /).to_h
  bodies = kernels.to_h { |k| [k, text_of[k].to_s[/\(param %0 "[^"]*" \(byval \(struct "([^"]+)"\)/, 1]] }
  members = Hash.new { |h, k| h[k] = {} }
  read = {}
  want = bodies.values.compact.uniq
  signatures = {}
  signature = lambda do |name|
    signatures[name] ||= begin
      line = text_of[name].to_s[/^\s*\(params .*$/].to_s
      types = []
      line.scan(/\(param %\d+ "[^"]*" /) { types << ir_type(line, $~.end(0))[0] }
      types
    end
  end
  until want.empty?
    named = Regexp.union(want.map { |n| %("#{n}") })
    text_of.each_value { |f| ir_members(f, members, signature) if f.start_with?("(function ") && f.match?(named) }
    want.each { |n| read[n] = true }
    want = members.values.flat_map { |m| m.values.flatten(1) }.filter_map { |t| ir_struct(t.is_a?(Array) && t[0] == "array" ? t[2] : t) }.uniq.reject { |n| read[n] }
  end
  bodies.transform_values { |b| b && !members[b].empty? ? ir_pointer_words(b, members, sizes).uniq.sort : nil }
end

# What a kernel does with addresses, from the code that it reaches after the passes (`functions`, `refs`): in the low byte the
# step in bytes of the places where it may read one from memory, 0x100 when it may store one, 0x200 when it calls through a
# pointer (a processor's launch looks at this one too). A step of 0: it makes an address from a number. The step is 8 unless a struct that holds a pointer has it, or itself, at another multiple (a packed struct:
# the offsets of such members and the sizes of such elements divide the step).
def kernel_address_flags(functions, refs, kernels)
  members = Hash.new { |h, k| h[k] = {} }
  lines = functions.transform_values { |f| f.gsub(/\((?=let |store |copy )/, "\n(") }   # (a function is one line here)
  signatures = {}
  signature = lambda do |name|
    signatures[name] ||= begin
      line = lines[name].to_s[/\A[^\n]*/].to_s
      types = []
      line.scan(/\(param %\d+ "[^"]*" /) { types << ir_type(line, $~.end(0))[0] }
      types
    end
  end
  lines.each_value { |f| ir_members(f, members, signature) }
  holds = {}
  hold = lambda do |type, inside|
    type = type[2] while type.is_a?(Array) && type[0] == "array"
    next true if ir_pointee(type)

    s = ir_struct(type)
    next false unless s && !inside[s]

    holds.fetch(s) { holds[s] = members[s].values.flatten(1).any? { |t| hold.call(t, inside.merge(s => true)) } }
  end
  kernels.to_h do |k|
    step = 8
    stores = false
    through = false
    reach(refs, [k]).each_key do |n|
      next unless (f = lines[n])

      step = 0 if f.include?("(i2p ")
      # a call through a pointer (a virtual one too): the address may be one of the host's code
      f.scan(/\(call /) { through ||= f[ir_type(f, $~.end(0))[1]..].match?(/\A\s*%/) }
      stores ||= f.match?(/\(store \(ptr [^\n]*?\) %\d+ |\(store \((?:struct|array) |\(p2i |\(copy |&"mem(?:cpy|move)"/)
      f.each_line do |line|
        next unless (m = line.match(/\A\s*\(let %\d+ /))

        type, stop = ir_type(line, m.end(0))
        at = line[stop..][/\A\s*\((?:offset %\d+|index %\d+ (?:%\d+|\([^()]*\))) (\d+)\)/, 1]
        step = step.gcd(at.to_i) if at && step.positive? && hold.call(ir_pointee(type), {})
      end
    end
    [k, step | (stores ? 0x100 : 0) | (through ? 0x200 : 0)]
  end
end

# The C compiler of a processor's kernels and its options, as scripts/nfcxx-cuda-device.rb has them for CUDA source.
def cpu_cc(target)
  common = ["-std=gnu11", "-O2", "-fwrapv", "-fno-strict-aliasing", "-fno-math-errno", "-fPIC", "-fvisibility=hidden", "-w", "-I#{CPU_DIR}",
            ENV["NFCXX_CUDA_FMAD"] == "0" ? "-ffp-contract=off" : "-ffp-contract=fast"]
  if target == "hexagon"
    tc = ENV["HEXAGON_TOOLCHAIN"].to_s
    cc = ENV["NFCXX_HEXAGON_CC"].to_s
    cc = tc.empty? ? "hexagon-clang" : "#{tc}/bin/hexagon-clang" if cc.empty?
    # The DSP's vector unit for the loops that its compiler vectorizes (integers; NFCXX_STDPAR_HVX=0: none). A block is one thread
    # that waits for no other, so no thread's vectors have to outlive a wait, as they would in CUDA source.
    hvx = ENV["NFCXX_STDPAR_HVX"] == "0" ? [] : ["-O3", "-mhvx", "-mhvx-length=128B", "-mhvx-ieee-fp", "-fvectorize"]
    [cc, "-m#{ENV["NFCXX_HEXAGON_ARCH"].to_s.empty? ? "v68" : ENV["NFCXX_HEXAGON_ARCH"]}", "-G0", *common, *hvx]
  else
    [ENV["NFCXX_CPU_CC"].to_s.empty? ? "cc" : ENV["NFCXX_CPU_CC"], *common, "-O3"]
  end
end

# hexagon-clang's cost model never vectorizes a loop over floats, though the vector unit has them (-mhvx-ieee-fp) and is several
# times as fast: the innermost loops that work on floats get the hint, with the 32 lanes of a float. The hint also lets the
# compiler reorder a float sum that such a loop makes: a reduction's (std::reduce asks for an operation whose order does not
# matter), and one that the program's own function makes in a loop of its own, whose last bits then differ from the host's.
# NFCXX_STDPAR_HVX_FLOAT=0: no hints.
def hint_float_loops(c)
  lines = File.readlines(c)
  open_loops = []   # [indent, line index, has a loop inside]
  hints = []
  lines.each_with_index do |l, i|
    if (m = l.match(/\A( *)for \(;;\) \{\s*\z/))
      open_loops.last[2] = true unless open_loops.empty?
      open_loops << [m[1].size, i, false]
    elsif !open_loops.empty? && l.match?(/\A {#{open_loops.last[0]}}\}\s*\z/)
      indent, from, nested = open_loops.pop
      body = lines[from..i].join
      hints << [from, indent] if !nested && body.match?(/\bf32\b/) && !body.match?(/\bf64\b/)
    end
  end
  hints.reverse_each { |from, indent| lines.insert(from, "#{" " * indent}_Pragma(\"clang loop vectorize_width(32)\")\n") }
  File.write(c, lines.join) unless hints.empty?
end

# The image of a processor's kernels (the one of CUDA source for the target): the C, compiled, packed. false when a step fails.
def cpu_image(target, ir, names, image, err)
  opts = err ? { err: err } : {}
  emit = "#{ROOT}/build/pathb-c-emit"
  c = "#{image}.c"
  cc = cpu_cc(target)
  return false unless pass_ok(emit, "--header=#{CPU_DIR}/nfcxx_kernel.h", *names.map { |k| "--kernel=#{k}" }, "--out=#{c}", ir, **opts)

  hint_float_loops(c) if target == "hexagon" && ENV["NFCXX_STDPAR_HVX"] != "0" && ENV["NFCXX_STDPAR_HVX_FLOAT"] != "0"
  if target == "hexagon"   # an object, which the runtime links with the DSP's side
    arch = "-m#{ENV["NFCXX_HEXAGON_ARCH"].to_s.empty? ? "v68" : ENV["NFCXX_HEXAGON_ARCH"]}"
    return false unless pass_ok(*cc, "-DNFC_TABLE=static", "-c", c, "-o", "#{c}.o", **opts) &&
                        pass_ok(cc[0], arch, "-nostdlib", "-r", "#{c}.o", "-o", "#{image}.so", **opts)
  else
    return false unless pass_ok(*cc, "-shared", c, "#{CPU_DIR}/kernel_rt.c", "-o", "#{image}.so", "-lm", **opts)
  end
  arch = target == "hexagon" ? "hexagon" : RbConfig::CONFIG["host_cpu"].sub(/\Aarm64\z/, "aarch64")
  pass_ok(emit, "--pack=#{image}", "--arch=#{arch}", "#{image}.so", **opts)
end

# The device pass: the source's kernels and their image (PTX, or a processor's). With `fallback`, the kernels that can be lowered.
def device_image(work, src, std, front, sm, fallback, target)
  none = [[], "", {}]
  ruby = ENV["RUBY"].to_s.empty? ? "ruby" : ENV["RUBY"]
  ir = File.join(work, "device.ir")
  front = front.map { |a| a.sub(/\A-iquote/, "-I") }   # the front end takes only -I
  # the device pass: exceptions stay on (the library's headers use them) and are stripped from the IR
  unless pass_ok({ "NFCXX_IR_DEVICE" => "1", "NFCXX_IR_RESTRICT" => "1" }, ruby, "#{ROOT}/scripts/pathb-dump.rb", "--ir", std,
                "-D__NFCXX_STDPAR_DEVICE__", "-include", HEADER, *front, src, out: ir)
    refuse("#{src}: the device pass does not compile it", fallback)
    return none
  end
  kernels = File.foreach(ir).filter_map { |l| l[/\A\(function "([^"]*__nfcxx_range_kernel[^"]*)"/, 1] }
  return none if kernels.empty?

  # The IR is that of the whole unit, the host's code too (100 MB for a file of OpenFOAM): the passes get only what the kernels
  # reach. What the host's code does with the globals is read on the way: the ones a store names directly (a type holds none of
  # @ $ %, so the match cannot run into another instruction), and every one named.
  stored = {}
  refs = {}   # function or global => the names it refers to
  text_of = {}
  other = []
  File.read(ir).split(/^(?=\()/).each do |f|
    used = names_in(f)
    here = used.to_h { |n| [n, true] }
    f.scan(/\(store (?:\w+|\([^@$%]*?\)) @"([^"]+)"/) { |m| stored[m[0]] = true if here[m[0]] }
    if (name = f[/\A\((?:function|global) "([^"]*)"/, 1])
      refs[name] = used
      text_of[name] = f
    else
      other << f
    end
  end
  device = reach(refs, kernels)
  named = {}   # by the host's code alone
  refs.each { |n, r| r.each { |m| named[m] = true unless m == n } unless device[n] }
  File.write("#{ir}.kernels", (other + text_of.select { |n, _| device[n] }.values).join)
  pointer_words = target == "hexagon" ? { words: kernel_pointer_words(text_of, other, kernels) } : {}
  text_of = refs = nil

  roots = File.join(work, "kernels")
  File.write(roots, kernels.map { |k| "#{k}\n" }.join)
  # (a processor's loops are left as they are: its C compiler unrolls and vectorizes them)
  loops = target ? [] : ["--unswitch", "--runtime-unroll"]
  unless pass_ok(ruby, "#{ROOT}/scripts/pathb-ir-opt.rb", "--strip-eh", "--inline", "--sroa", "--device-module", *loops, *INLINE_ALL, "--kernel-roots=#{roots}", "#{ir}.kernels", out: "#{ir}.opt")
    refuse("#{src}: the IR passes failed", fallback)
    return none
  end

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
  opt_refs = {}
  functions.merge(globals).each { |n, f| opt_refs[n] = names_in(f) }
  pointer_words[:flags] = kernel_address_flags(functions, opt_refs, kernels) if %w[cpu hexagon].include?(target)

  unusable = globals.keys.select do |n|
    next false if n.include?("nfcxx_block_partials")   # a kernel's shared memory

    constant = globals[n].match?(/\A\(global "[^"]*" (\(array \d+ )*\(const /)
    # a const object with zeros that code outside the kernels names may be one that a constructor fills at run time
    filled = globals[n].include?("(zero ") && named[n]
    !constant || stored[n] || filled
  end.to_h { |n| [n, true] }
  kernels = kernels.select do |k|
    bad = reach(opt_refs, [k]).each_key.find { |n| unusable[n] }
    next true unless bad

    refuse("a par_unseq loop reaches the host variable #{bad}: its kernel would have its own copy. " \
           "Capture the value, or a pointer to it, in the functor.", fallback)
    false
  end

  emit = "#{ROOT}/build/pathb-ptx-emit"
  run({}, "ninja", "-C", "#{ROOT}/tools/pathb-ptx-emit", out: File.join(work, "ninja.log"))
  if target
    run({}, "ninja", "-C", "#{ROOT}/tools/pathb-c-emit", out: File.join(work, "ninja.log"))
    run({}, "ninja", "-C", CPU_DIR, out: File.join(work, "ninja.log"))
  end
  ptx_file = File.join(work, "device.ptx")
  lower = lambda do |names, ptx_out, err|
    reached = reach(opt_refs, names)
    text = forms.select do |f|
      f.start_with?("(abi-type ", "(ir-module ") || reached[f[/\A\((?:function|global) "([^"]*)"/, 1]]
    end.join
    # (nfc_exp2f is the header's own, with a GPU's result for small arguments: the library's is nfc_c_exp2f)
    (target ? MATH + CPU_MATH : MATH).each { |m| text.gsub!(%(&"#{m}"), %(&"__nfcxx_#{m == "exp2f" ? "c_exp2f" : m}")) unless functions[m] }
    File.write("#{ptx_out}.ir", text)
    next cpu_image(target, "#{ptx_out}.ir", names, ptx_out, err) if target

    # NFCXX_CUDA_CHECKS=0: no null-pointer and array-bounds traps in device code, as for .cu files
    checks = ENV["NFCXX_CUDA_CHECKS"] == "0" ? ["--checks=off"] : []
    pass_ok(emit, "--emit", "--sm=#{sm}", "--f2i=convert", "--int=gpu", *checks, *names.map { |k| "--kernel=#{k}" }, "#{ptx_out}.ir",
           out: ptx_out, **(err ? { err: err } : {}))
  end
  return none if kernels.empty?

  unless lower.call(kernels, ptx_file, fallback ? File.join(work, "emit.log") : nil)
    exit($?.exitstatus || 1) unless fallback
    # one at a time, to keep the ones that do lower
    kernels = kernels.each_with_index.select do |k, i|
      log = File.join(work, "emit#{i}.log")
      ok = lower.call([k], File.join(work, "one#{i}.ptx"), log)
      refuse("a par_unseq loop: #{File.foreach(log).first.to_s.strip[0, 200]}", true) unless ok
      ok
    end.map(&:first)
    return none if kernels.empty? || !lower.call(kernels, ptx_file, nil)
  end
  [kernels, File.binread(ptx_file), pointer_words]
end

front = []   # what both passes see
host_flags = []   # of the host compiler only
link = []
src = nil
out = nil
opt = "-O2"
std = "-std=c++17"
sm = ENV["NFCXX_SM"].to_s.empty? ? "75" : ENV["NFCXX_SM"]
target = ENV["NFCXX_STDPAR_TARGET"].to_s
compile_only = keep = false
image_source = nil
fallback = !ENV["NFCXX_STDPAR_FALLBACK"].to_s.empty?
args = ARGV.dup
until args.empty?
  a = args.shift
  case a
  when "-o" then out = args.shift
  when "-c" then compile_only = true
  when "--keep-ir" then keep = true
  when "--fallback" then fallback = true
  when /\A--sm=(\d+)\z/ then sm = $1
  when /\A--target=(.*)\z/ then target = $1
  when /\A--image-source=(.*)\z/ then image_source = $1
  when /\A-std=/ then std = a
  when /\A-O/ then opt = a
  when "-I", "-D", "-U", "-isystem", "-iquote" then front << a << args.shift
  when /\A-(I|D|U|iquote)/ then front << a
  when "-MF", "-MT", "-MQ" then host_flags << a << args.shift
  when "-L", "-l" then link << a << args.shift
  when /\.(cpp|cc|cxx|C)\z/
    abort "stdpar-build: one source file at a time (link the objects of -c)" if src
    src = a
  when /\A-(l|L|Wl,)/ then link << a
  when /\A-/ then host_flags << a
  else link << a
  end
end
abort "usage: scripts/stdpar-build.rb [-I dir] [-D mac] [-c] prog.cpp -o prog" unless src && out
front << "-I#{ROOT}/lib/stdpar"   # nfcxx_stdexec.hpp, the scheduler for stdexec
abort "stdpar-build: --target is nvidia, cpu or hexagon" unless ["", "nvidia", "cpu", "hexagon"].include?(target)
target = nil if ["", "nvidia"].include?(target)
front << "-D__NFCXX_STDPAR_CPU__" if target   # both passes: the host's launches go through the processor's runtime

work = keep ? "#{out}.stdpar" : Dir.mktmpdir("stdpar")
FileUtils.mkdir_p(work)
at_exit { FileUtils.rm_rf(work) unless keep }

nfcxx = "#{ROOT}/nfcxx"
host = File.join(work, "host.o")
run({}, nfcxx, std, opt, *host_flags, "-include", HEADER, *front, "-c", src, "-o", host)
launches = IO.popen(["nm", host], &:read).include?("nfcxx_stdpar6imagesE")
kernels, ptx, pointer_words = launches ? device_image(work, src, std, front, sm, fallback, target) : [[], "", {}]

reg = File.join(work, "image.cpp")
File.open(reg, "w") do |f|
  f.puts %(#include "#{ROOT}/lib/stdpar/nfcxx_stdpar_new.hpp")
  unless kernels.empty?
    f.puts "namespace {"
    f.puts "const unsigned char ptx[] = {#{(ptx.bytes << 0).each_slice(40).map { |s| s.join(",") }.join(",\n")}};"
    f.puts "const char *const names[] = {#{kernels.map { |k| "\"#{k}\"" }.join(", ")}};"
    lists = kernels.each_with_index.map do |k, i|
      w = pointer_words[:words]&.fetch(k, nil)
      f.puts "const int words#{i}[] = {#{[w.size, *w].join(", ")}};" if w
      w ? "words#{i}" : "nullptr"
    end
    f.puts "const int *const words[] = {#{lists.join(", ")}};"
    flags = pointer_words[:flags]
    f.puts "const int flags[] = {#{kernels.map { |k| flags[k] }.join(", ")}};" if flags
    f.puts "nfcxx_stdpar::image image = {reinterpret_cast<const char *>(ptx), names, #{kernels.size}, nullptr, nullptr, words, #{flags ? "flags" : "nullptr"}};"
    f.puts "nfcxx_stdpar::image_registrar registrar(&image);"
    f.puts "}"
  end
end

File.write(image_source, File.read(reg).sub(%(#include "#{ROOT}/lib/stdpar/nfcxx_stdpar_new.hpp"), %(#include "nfcxx_stdpar_new.hpp"))) if image_source
regobj = File.join(work, "image.o")
pic = host_flags.grep(/\A-f(PIC|pic)\z/)
run({}, nfcxx, std, "-O1", *pic, *(target ? ["-D__NFCXX_STDPAR_CPU__"] : []), "-c", reg, "-o", regobj)
if compile_only
  run({}, "ld", "-r", host, regobj, "-o", out)
else
  tbb = File.exist?("/usr/include/tbb/version.h") ? ["-ltbb"] : []
  rt = target ? ["-L#{ROOT}/build", "-lnfcxx_cudart_cpu", "-Wl,-rpath,#{ROOT}/build"] : []
  run({}, nfcxx, *host_flags, host, regobj, *link, *rt, "-ldl", *tbb, "-o", out)
end
