#!/usr/bin/env ruby
# frozen_string_literal: true

# Random signatures, for the calling convention: PREFIX.il and PREFIX.c. Each function exists three times, in IL twice (the second
# goes to another file, PREFIX.2.il) and in C. Its parameters are numbers and structures, by value, some of them behind an
# ellipsis, and it returns one or the other. All three mix their arguments' fields into a number; callers in IL and in C
# call each, and the C program says which of them do not agree. The IL's functions move the stack pointer (a dynamic alloc) as well.
# For arm64_apple also of bytes and halfwords, whose values are not extended: its callers do that; and structures aligned on 16 bytes.
# For arm64 also of bytes and halfwords, which the function that takes them extends, and whoever uses a result.
# For i386 and i386_regparm3 also of bytes and halfwords (which nobody extends in a result of gcc's), without floats, and without longs in structures (which C aligns on 4 there).
# For csky, csky_fpu, rv32, rv32i and mips_psp also of bytes and halfwords, which whoever passes or returns them extends.
#   abi.rb SEED COUNT PREFIX [arm64|arm64_apple|i386|i386_regparm3|rv32|rv32i|csky|csky_fpu|mips_psp]
class Abi
  FIELDS = { "b" => ["signed char", 1], "h" => ["short", 2], "w" => ["int", 4], "l" => ["long", 8], "s" => ["float", 4],
             "d" => ["double", 8] }.freeze
  SCALARS = %w[w l s d].freeze
  NARROW = { "sb" => "signed char", "ub" => "unsigned char", "sh" => "short", "uh" => "unsigned short" }.freeze
  Struct = ::Struct.new(:name, :fields, :align)

  def initialize(seed, count, arch)
    narrow = arch == "arm64_apple"
    ia32 = arch.start_with?("i386")
    csky = arch.start_with?("csky", "mips", "rv32")
    @callee = arch == "arm64"
    @ia32 = ia32
    @words = ia32 || csky
    @p = @words ? "w" : "l"   # the class of an address
    @kinds = ia32 ? [%w[b h w], %w[w], %w[b], %w[b h]] : [%w[b h w l], %w[s d], FIELDS.keys, %w[b], %w[b h], %w[s]]
    @scalars = (ia32 ? %w[w l] : SCALARS) + (narrow || @words || @callee ? NARROW.keys : [])
    @r = Random.new(seed)
    @structs = Array.new(8) { |i| Struct.new("t#{i}", fields, narrow && @r.rand < 0.3 ? 16 : nil) }
    @count = count
  end

  def pick(list) = list[@r.rand(list.length)]

  # [letter, how many]
  def fields
    kind = pick(@kinds)
    most = @r.rand < 0.15 ? 90 : 7
    Array.new(@r.rand(1..4)) { [pick(kind), @r.rand < 0.4 ? @r.rand(1..most) : 1] }
  end

  def type = @r.rand < 0.5 ? pick(@scalars) : pick(@structs)
  def il(type) = type.is_a?(Struct) ? ":#{type.name}" : type
  def c(type) = type.is_a?(Struct) ? "struct #{type.name}" : NARROW[type] || FIELDS[type][0]

  def types
    il = @structs.map { |s| "type :#{s.name} = #{"align 16 " if s.align}{ #{s.fields.map { |f, n| "#{f} #{n}" }.join(", ")} }\n" }
    c = @structs.map do |s|
      f = s.fields.each_with_index.map { |(t, n), i| "#{FIELDS[t][0]} f#{i}[#{n}];" }.join(" ")
      m = s.fields.each_with_index.map { |(_, n), i| "for (int i = 0; i < #{n}; i++) mixd(p->f#{i}[i]);" }.join(" ")
      g = s.fields.each_with_index.map { |(_, n), i| "for (int i = 0; i < #{n}; i++) p->f#{i}[i] = (seed = seed * 13 + 7) % 101;" }.join(" ")
      "struct #{s.name} { #{f} }#{" __attribute__((aligned(16)))" if s.align};\nvoid mix_#{s.name}(struct #{s.name} *p) { #{m} }\n" \
        "void fill_#{s.name}(struct #{s.name} *p, unsigned seed) { #{g} }\nstruct #{s.name} r_#{s.name}, a_#{s.name}[12];\n"
    end
    [il.join, c.join]
  end

  def letter(type) = NARROW.key?(type) ? "w" : type

  def mix(type, value)
    type.is_a?(Struct) ? "call $mix_#{type.name}(#{@p} #{value})" : "call $mix#{letter(type)}(#{letter(type)} #{value})"
  end

  def function(k)
    ret = type
    ret = "w" if (@ia32 || @callee) && NARROW.key?(ret)
    params = Array.new(@r.rand(1..10)) { type }
    more = @r.rand < 0.4 ? Array.new(@r.rand(12)) { pick(@ia32 ? %w[w l] : %w[w l d]) } : nil
    dots = more ? ", ..." : ""
    result = ret.is_a?(Struct) ? "$r_#{ret.name}" : { "w" => "77", "l" => "-5000000000", "s" => "s_1.5", "d" => "d_-2.25" }.fetch(ret, "1000077")
    body = params.each_with_index.map { |t, i| "  #{mix(t, "%p#{i}")}" }
    if @r.rand < 0.5
      body << "  %n =l and %seed, 63"
      body << "  %nw =w copy %n" if @words
      body << "  %m =#{@p} alloc#{@words ? 16 : 8} #{@words ? "%nw" : "%n"}" << "  call $touch(#{@p} %m, l %n)"
    end
    if more
      body << "  %ap =#{@p} alloc8 24" << "  vastart %ap"
      more.each_with_index { |t, i| body << "  %v#{i} =#{t} vaarg %ap" << "  #{mix(t, "%v#{i}")}" }
    end
    head = "#{il(ret)} $NAME(l %seed, #{params.each_with_index.map { |t, i| "#{il(t)} %p#{i}" }.join(", ")}#{dots})"
    define = lambda { |name| "export function #{head.sub("NAME", name)} {\n@start\n#{body.join("\n")}\n  ret #{result}\n}\n" }
    args = (params + (more || [])).each_with_index.map do |t, i|
      if t.is_a?(Struct) then ["$a_#{t.name}_#{i}", "a_#{t.name}[#{i}]"]
      elsif %w[s d].include?(t) then ["#{t}_#{i}.5", "(#{c(t)})#{i}.5"]
      else ["#{-i * 1000 - 1}", "(#{c(t)})#{-i * 1000 - 1}"]
      end
    end
    all = params + (more || [])
    addresses = []
    list = all.each_with_index.map do |t, i|
      dot = more && i == params.length ? "..., " : ""
      next "#{dot}#{t} #{args[i][0]}" unless t.is_a?(Struct)

      addresses << "  %a#{i} =#{@p} call $at_#{t.name}(w #{i})"
      "#{dot}#{il(t)} %a#{i}"
    end
    list << "..." if more && more.empty?
    call = lambda do |name, target|
      "export function l $#{name}(l %seed) {\n@start\n#{addresses.join("\n")}\n  %r =#{il(ret)} call $#{target}(l %seed, #{list.join(", ")})\n" \
        "  #{mix(ret, "%r")}\n  ret 0\n}\n"
    end
    proto = "#{c(ret)} NAME(long seed, #{params.each_with_index.map { |t, i| "#{c(t)} p#{i}" }.join(", ")}#{dots})"
    cmix = ->(t, v) { t.is_a?(Struct) ? "mix_#{t.name}(&#{v});" : "mix#{letter(t)}(#{v});" }
    cresult = ret.is_a?(Struct) ? "r_#{ret.name}" : { "w" => "77", "l" => "-5000000000", "s" => "1.5f", "d" => "-2.25" }.fetch(ret, "1000077")
    va = more ? "va_list ap; va_start(ap, p#{params.length - 1}); #{more.map { |t| "mix#{t}(va_arg(ap, #{c(t)}));" }.join(" ")} va_end(ap);" : ""
    csrc = "#{proto.sub("NAME", "f#{k}")};\n#{proto.sub("NAME", "g#{k}")};\n#{proto.sub("NAME", "h#{k}")} { " \
           "#{params.each_with_index.map { |t, i| cmix[t, "p#{i}"] }.join(" ")} #{va} return #{cresult}; }\n" \
           "long ff#{k}(long), fg#{k}(long), fh#{k}(long), gf#{k}(long);\n"
    cargs = args.map(&:last).join(", ")
    checks = %w[h f g].map { |n| "{ h = 5; #{c(ret)} r = #{n}#{k}(17, #{cargs}); #{cmix[ret, "r"]} is(\"C calls #{n}#{k}\"); }" }
    checks += %w[ff fg fh gf].map { |n| "{ h = 5; #{n}#{k}(29); is(\"#{n}#{k}\"); }" }
    [define["f#{k}"] + call["ff#{k}", "f#{k}"] + call["fg#{k}", "g#{k}"] + call["fh#{k}", "h#{k}"],
     define["g#{k}"] + call["gf#{k}", "f#{k}"], csrc, "  first = 1;\n  #{checks.join("\n  ")}\n"]
  end

  def write(prefix)
    il, c = types
    parts = Array.new(@count) { |k| function(k) }
    at = @structs.map { |s| "struct #{s.name} *at_#{s.name}(int i) { return &a_#{s.name}[i % 12]; }\n" }.join
    fill = @structs.map { |s| "  fill_#{s.name}(&r_#{s.name}, 3);\n  for (int i = 0; i < 12; i++) fill_#{s.name}(&a_#{s.name}[i], i + 9);\n" }.join
    c = c.gsub(/\[12\];$/, "[32];")
    at = at.gsub("i % 12", "i")
    fill = fill.gsub("i < 12", "i < 32")
    File.write("#{prefix}.il", il + parts.map { |p| p[0] }.join)
    File.write("#{prefix}.2.il", il + parts.map { |p| p[1] }.join)
    File.write("#{prefix}.c", <<~C)
      #include <stdarg.h>
      #include <stdio.h>
      #include <string.h>
      static unsigned long h, want;
      static int first, bad;
      void mixd(double d) { unsigned long x; memcpy(&x, &d, 8); h = (h ^ x) * 0x100000001b3ul; h ^= h >> 29; }
      void mixw(int x) { mixd(x); }
      void mixl(long x) { mixd(x); }
      void mixs(float x) { mixd(x); }
      void touch(char *p, long n) { memset(p, 0x5a, n); if ((long)p & 15) bad = 1, puts("a misaligned alloc"); }
      static void is(const char *what) {
        if (first) want = h, first = 0;
        if (h != want) bad = 1, printf("%s differs\\n", what);
      }
      #{c}#{at}#{parts.map { |p| p[2] }.join}
      int main(void) {
      #{fill}#{parts.map { |p| p[3] }.join}
        return bad;
      }
    C
  end
end

if $PROGRAM_NAME == __FILE__
  seed, count, prefix, arch = ARGV
  Abi.new(seed.to_i, count.to_i, arch.to_s).write(prefix)
end
