#!/usr/bin/env ruby
# frozen_string_literal: true

# Random functions in QBE's IL and a C program that calls them and prints what they compute, what they pass to external
# functions and what they leave in memory: PREFIX.il and PREFIX.c. The functions are defined for every input (shifts
# below 32, divisors that are not 0 or -1, addresses inside of the 256 bytes of an object, loops of 1 to 8 turns), and
# they negate no float, so that every NaN is the default one: two code generators have to agree on all of it.
#   fuzz.rb SEED COUNT PREFIX
class Fuzz
  INTS = [0, 1, -1, 2, 3, 5, 7, 8, 9, 10, 12, 16, 24, 31, 32, 63, 64, 100, 127, 128, 255, 256, 1000, 4095, 65_535, 65_536,
          1_000_003, 2**31 - 1, -2**31, -7, -128, -10].freeze
  LONGS = (INTS + [2**32 - 1, 2**32, 2**40, 2**63 - 1, -2**63, 12_345_678_901_234_567]).freeze
  FLOATS = %w[0 1 -1 0.5 3.25 100 -7.75].freeze
  DIVISORS = [2, 3, 4, 5, 7, 8, 10, 16, 25, 100, 125, 641, 1000, 1024, 86_400, 1_000_000_007].freeze
  INT_COMPARES = %w[eq ne sge sgt sle slt uge ugt ule ult].freeze
  FP_COMPARES = %w[eq ne ge gt le lt o uo].freeze
  PARAMS = [%w[%a w], %w[%b l], %w[%c d], %w[%d s], %w[%e w], %w[%g l]].freeze

  def initialize(random, number)
    @r = random
    @n = number
    @lines = []
    @tmps = @labels = 0
  end

  def pick(list) = list[@r.rand(list.length)]
  def tmp = "%t#{@tmps += 1}"
  def label = "@b#{@labels += 1}"
  def put(line) = @lines << "  #{line}"

  # NAME =CLS OP: a new temporary
  def let(cls, op, name = tmp)
    put("#{name} =#{cls} #{op}")
    name
  end

  # the block that the lines are in
  def block = @lines.reverse_each.find { |l| l.start_with?("@") }

  # a value of the class: a constant, or one of the temporaries, mostly a recent one
  def val(env, cls, const = 0.25)
    known = env.select { |_, c| c == cls }.map(&:first)
    if known.empty? || @r.rand < const
      return cls == "w" ? pick(INTS) : cls == "l" ? pick(LONGS) : "#{cls}_#{pick(FLOATS)}"
    end

    pick(@r.rand < 0.6 ? known.last(6) : known)
  end

  # an address in the global, the frame or the caller's object, in the forms that addressing modes are made of
  def address(env)
    base = pick(%w[$mem %fr %pm $mem])
    k = @r.rand
    return let("l", "add #{base}, #{@r.rand(30) * 8}") if k < 0.4

    if k < 0.7
      index = let("l", "and #{val(env, "l")}, 31")
      return let("l", "add #{base}, #{let("l", @r.rand < 0.5 ? "mul #{index}, 8" : "shl #{index}, 3")}")
    end
    index = let("l", "ext#{pick(%w[s u])}w #{let("w", "and #{val(env, "w")}, 15")}")
    let("l", "add #{let("l", "add #{let("l", "mul #{index}, 8")}, #{@r.rand(16) * 8}")}, #{base}")
  end

  def float(env, cls)
    case @r.rand
    when 0...0.5 then let(cls, "#{pick(%w[add sub mul add])} #{val(env, cls)}, #{val(env, cls)}")
    when 0.5...0.6 then let(cls, "sub #{cls}_0, #{val(env, cls)}")
    when 0.6...0.75 then let(cls, "#{pick(%w[swtof uwtof])} #{val(env, "w")}")
    when 0.75...0.8 then let(cls, "sltof #{val(env, "l")}")
    when 0.8...0.9 then let(cls, cls == "d" ? "exts #{val(env, "s")}" : "truncd #{val(env, "d")}")
    else let(cls, "load#{cls} #{address(env)}")
    end
  end

  def division(env, cls)
    op = pick(%w[div rem udiv urem])
    return let(cls, "#{op} #{val(env, cls, 0.05)}, #{pick(DIVISORS)}") if @r.rand < 0.6

    by = let(cls, "and #{let(cls, "or #{val(env, cls)}, 1")}, 1048575")
    let(cls, "#{op} #{val(env, cls, 0.05)}, #{by}")
  end

  def store(env)
    to = address(env)
    case @r.rand
    when 0...0.4 then put("store#{pick(%w[b h w])} #{val(env, "w")}, #{to}")
    when 0.4...0.85 then put("storel #{val(env, "l")}, #{to}")
    else put("stored #{val(env, "d")}, #{to}")
    end
  end

  # to an external function, or to one of the functions before this one (%dep bounds the depth)
  def call(env, cls)
    if @n.zero? || @r.rand < 0.5
      args = %w[w l d w l s w l w].map { |c| "#{c} #{val(env, c)}" }.join(", ")
      return [let(cls, "call $ext#{cls}(#{args})"), cls]
    end
    args = %w[w l d s w l].map { |c| "#{c} #{val(env, c)}" }.join(", ")
    [let("l", "call $f#{@r.rand(@n)}(#{args}, l %pm, w %dep1)"), "l"]
  end

  def instruction(env)
    if @r.rand < 0.15
      cls = pick(%w[s d])
      env << [float(env, cls), cls]
      return
    end
    cls = pick(%w[w l])
    v =
      case @r.rand
      when 0...0.38 then let(cls, "#{pick(%w[add add sub mul and or xor])} #{val(env, cls)}, #{val(env, cls, 0.35)}")
      when 0.38...0.46
        by = @r.rand < 0.6 ? @r.rand(32) : let("w", "and #{val(env, "w")}, 31")
        let(cls, "#{pick(%w[shl shr sar])} #{val(env, cls)}, #{by}")
      when 0.46...0.52 then division(env, cls)
      when 0.52...0.6
        of, cls = cls, "w"
        let("w", "c#{pick(INT_COMPARES)}#{of} #{val(env, of)}, #{val(env, of, 0.4)}")
      when 0.6...0.63
        of, cls = pick(%w[s d]), "w"
        let("w", "c#{pick(FP_COMPARES)}#{of} #{val(env, of)}, #{val(env, of)}")
      when 0.63...0.72
        let(cls, "ext#{pick(cls == "l" ? %w[sb ub sh uh sw uw] : %w[sb ub sh uh])} #{val(env, "w", 0.02)}")
      when 0.72...0.74 then let(cls, "neg #{val(env, cls)}")
      when 0.74...0.76
        low = let("w", "copy #{val(env, "l")}")
        let(cls, cls == "l" ? "extsw #{low}" : "add #{low}, 1")
      when 0.76...0.86
        whole = cls == "l" ? ["loadl"] * 4 : ["loadw"] * 3
        let(cls, "#{pick(%w[loadsb loadub loadsh loaduh loadsw loaduw] + whole)} #{address(env)}")
      when 0.86...0.89
        at = address(env)   # a read, an operation and a write of one place
        x = let(cls, "load#{cls} #{at}")
        let(cls, "#{pick(%w[add sub and or xor])} #{x}, #{val(env, cls)}").tap { |y| put("store#{cls} #{y}, #{at}") }
      when 0.89...0.95 then return store(env)
      else
        r, cls = call(env, cls)
        r
      end
    env << [v, cls]
  end

  # Structured statements. The lines go on in the block at its end, and env has what is defined there.
  def body(env, depth)
    @r.rand(1..4).times do
      @r.rand(1..8).times { instruction(env) }
      next if depth <= 0

      case @r.rand
      when 0...0.4 then branch(env, depth)
      when 0.4...0.75 then loop_(env, depth)
      when 0.75...0.85 then switch(env)
      end
    end
  end

  def branch(env, depth)
    yes, no, join = label, label, label
    put("jnz #{val(env, "w", 0.02)}, #{yes}, #{no}")
    arms = [yes, no].map do |l|
      @lines << l
      e = env.dup
      body(e, depth - 1) if l == yes || @r.rand < 0.6
      from = block
      put("jmp #{join}")
      [from, e]
    end
    @lines << join
    @r.rand(5).times do
      cls = pick(%w[w w l l l d])
      env << [let(cls, "phi " + arms.map { |l, e| "#{l} #{val(e, cls)}" }.join(", ")), cls]
    end
  end

  def loop_(env, depth)
    head, inside, exit = label, label, label
    before = block
    put("jmp #{head}")
    @lines << head
    at = @lines.length
    i = tmp
    phis = Array.new(@r.rand(6)) { pick(%w[w w l l l d s]) }.map { |c| [tmp, c, val(env, c)] }
    e = env + [[i, "w"]] + phis.map { |v, c, _| [v, c] }
    @r.rand(3).times { instruction(e) }
    turns = @r.rand(1..8)
    if @r.rand < 0.5   # tested at the top
      put("jnz #{let("w", "csltw #{i}, #{turns}")}, #{inside}, #{exit}")
      @lines << inside
      last = e.dup
      body(last, depth - 1)
      nexti = let("w", "add #{i}, 1")
      latch = block
      put("jmp #{head}")
    else
      last = e
      body(last, depth - 1)
      nexti = let("w", "add #{i}, 1")
      latch = block
      put("jnz #{let("w", "csltw #{nexti}, #{turns}")}, #{head}, #{exit}")
    end
    heads = ["  #{i} =w phi #{before} 0, #{latch} #{nexti}"]
    phis.each { |v, c, first| heads << "  #{v} =#{c} phi #{before} #{first}, #{latch} #{val(last, c, 0.1)}" }
    @lines.insert(at, *heads)
    @lines << exit
    env.replace(e)
  end

  def switch(env)
    to = Array.new(@r.rand(2..6)) { label }
    join = label
    put("jtab #{let("w", "and #{val(env, "w")}, 7")}, #{to.rotate(-1).join(", ")}")
    from = to.map do |l|
      @lines << l
      e = env.dup
      body(e, 0)
      put("jmp #{join}")
      "#{block} #{val(e, "l")}"
    end
    @lines << join
    env << [let("l", "phi #{from.join(", ")}"), "l"]
  end

  def function
    @lines = ["@s", "  %fr =l alloc16 256", "  %dep1 =w sub %dep, 1", "  %over =w cslew %dep, 0", "  jnz %over, @no, @go",
              "@no", "  ret %b", "@go"]
    (0...256).step(8) { |o| put("storel #{o * 7919}, #{let("l", "add %fr, #{o}", "%z#{o}")}") }
    env = PARAMS.map(&:dup)
    body(env, pick([0, 1, 2, 2, 3]))
    hash = "0"
    (env.last(14) + env.first(6)).each do |v, cls|
      v = let("w", "cast #{v}") if cls == "s"
      v = let("l", cls == "d" ? "cast #{v}" : "extuw #{v}") unless cls == "l"
      hash = let("l", "xor #{let("l", "mul #{hash}, 31")}, #{v}")
    end
    put("ret #{hash}")
    "export function l $f#{@n}(w %a, l %b, d %c, s %d, w %e, l %g, l %pm, w %dep) {\n#{@lines.join("\n")}\n}\n"
  end

  def self.driver(count)
    <<~C
      #include <math.h>
      #include <stdio.h>
      #include <string.h>
      #define N #{count}
      typedef long fn(int, long, double, float, int, long, char *, int);
      extern fn #{Array.new(count) { |i| "f#{i}" }.join(", ")};
      static fn *const f[N] = {#{Array.new(count) { |i| "f#{i}" }.join(", ")}};
      char mem[512] __attribute__((aligned(16)));
      static unsigned long h;
      static int calls;
      static void mix(unsigned long x) { h = (h ^ x) * 0x100000001b3ul; }
      static unsigned long bits(double d) {
        unsigned long x;
        if (isnan(d)) return 7;
        memcpy(&x, &d, 8);
        return x;
      }
      long extl(int a, long b, double c, int d, long e, float g, int i, long j, int k) {
        mix(a), mix(b), mix(bits(c)), mix(d), mix(e), mix(bits(g)), mix(i), mix(j), mix(k);
        return (h >> 7) ^ ++calls;
      }
      int extw(int a, long b, double c, int d, long e, float g, int i, long j, int k) {
        return extl(a, b, c, d, e, g, i, j, k) & 0xffff;
      }
      int main(void) {
        for (int i = 0; i < N; i++)
          for (int k = 0; k < 4; k++) {
            char pm[512];
            for (int j = 0; j < 512; j++) mem[j] = j * 7 + i, pm[j] = j * 3 + k;
            h = 5, calls = 0;
            long r = f[i](k * 1000 - 17, k * 0x123456789l - 3, k * 1.5 - 2, k - .25f, -k * 77, i + k * 5, pm, 3);
            unsigned long m = 0;
            for (int j = 0; j < 512; j++) m = m * 31 + (unsigned char)mem[j] + pm[j] * 17;
            printf("f%d.%d %lx %lx %lx\\n", i, k, r, h, m);
            fflush(stdout);
          }
        return 0;
      }
    C
  end
end

if $PROGRAM_NAME == __FILE__
  seed, count, prefix = ARGV
  random = Random.new(seed.to_i)
  count = count.to_i
  File.write("#{prefix}.il", Array.new(count) { |i| Fuzz.new(random, i).function }.join)
  File.write("#{prefix}.c", Fuzz.driver(count))
end
