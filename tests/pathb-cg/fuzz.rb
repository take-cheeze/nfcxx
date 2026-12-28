#!/usr/bin/env ruby
# frozen_string_literal: true

# Random functions in the IL and a C program that calls them and prints what they compute, what they pass to external
# functions and what they leave in memory: PREFIX.il and PREFIX.c. The functions are defined for every input (shifts
# below 32, divisors that are not 0 or -1, addresses inside of the 256 bytes of an object, loops of 1 to 8 turns), and
# they negate no float, so that every NaN is the default one: il-c.rb's C++ and the code generator have to agree on all of it.
#   fuzz.rb SEED COUNT PREFIX [TARGET]
# Not for x86-64 Linux, and its form for the other targets: arm64, rv64: no floats as unsigned numbers that these cannot hold. i386,
# i386_regparm3: addresses are words, and there are no floats, nor landing pads. csky, csky_fpu: addresses are words, and there are no landing pads (tests/csky has them).
# rv32, rv32i: as csky. mips_psp: as csky, and a float that is not finite becomes 0 where it is made (the driver's fin): a NaN's bits are libgcc's and the
# emulator's there, not what il-c.rb's reference has.
class Fuzz
  INTS = [0, 1, -1, 2, 3, 5, 7, 8, 9, 10, 12, 16, 24, 31, 32, 63, 64, 100, 127, 128, 255, 256, 1000, 4095, 65_535, 65_536,
          1_000_003, 2**31 - 1, -2**31, -7, -128, -10].freeze
  LONGS = (INTS + [2**32 - 1, 2**32, 2**40, 2**63 - 1, -2**63, 12_345_678_901_234_567]).freeze
  FLOATS = %w[0 1 -1 0.5 3.25 100 -7.75].freeze
  DIVISORS = [2, 3, 4, 5, 7, 8, 10, 16, 25, 100, 125, 641, 1000, 1024, 86_400, 1_000_000_007].freeze
  INT_COMPARES = %w[eq ne sge sgt sle slt uge ugt ule ult].freeze
  FP_COMPARES = %w[eq ne ge gt le lt o uo].freeze
  PARAMS = [%w[%a w], %w[%b l], %w[%c d], %w[%d s], %w[%e w], %w[%g l]].freeze

  def initialize(random, number, arch)
    @r = random
    @x86 = arch.nil?
    @ia32 = arch.to_s.start_with?("i386")
    @mips = arch.to_s.start_with?("mips")
    @csky = arch.to_s.start_with?("csky", "rv32") || @mips
    @words = @ia32 || @csky
    @pads = !@words
    @p = @words ? "w" : "l"   # the class of an address
    @params = PARAMS.map { |v, c| [v, flat(c)] }
    @n = number
    @lines = []
    @tmps = @labels = 0
  end

  def pick(list) = list[@r.rand(list.length)]
  # the class, or for i386 the one that takes the place of a float's
  def flat(cls) = @ia32 ? { "d" => "l", "s" => "w" }.fetch(cls, cls) : cls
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
    return let(@p, "add #{base}, #{@r.rand(30) * 8}") if k < 0.4

    if k < 0.7
      index = let(@p, "and #{val(env, @p)}, 31")
      return let(@p, "add #{base}, #{let(@p, @r.rand < 0.5 ? "mul #{index}, 8" : "shl #{index}, 3")}")
    end
    index = let(@p, "ext#{pick(%w[s u])}#{@words ? "h" : "w"} #{let("w", "and #{val(env, "w")}, 15")}")
    let(@p, "add #{let(@p, "add #{let(@p, "mul #{index}, 8")}, #{@r.rand(16) * 8}")}, #{base}")
  end

  def float(env, cls)
    v =
      case @r.rand
      when 0...0.5 then let(cls, "#{pick(%w[add sub mul add])} #{val(env, cls)}, #{val(env, cls)}")
      when 0.5...0.6 then let(cls, "sub #{cls}_0, #{val(env, cls)}")
      when 0.6...0.75 then let(cls, "#{pick(%w[swtof uwtof])} #{val(env, "w")}")
      when 0.75...0.8 then let(cls, "#{pick(%w[sltof ultof])} #{val(env, "l")}")
      when 0.8...0.9 then let(cls, cls == "d" ? "exts #{val(env, "s")}" : "truncd #{val(env, "d")}")
      else let(cls, "load#{cls} #{address(env)}")
      end
    finite(v, cls)
  end

  # mips_psp: the reference is another machine's, whose NaN has other bits: a float that is not finite becomes 0 (the driver's fin)
  def finite(v, cls) = @mips && %w[s d].include?(cls) ? let(cls, "call $fin#{cls}(#{cls} #{v})") : v

  def division(env, cls)
    op = pick(%w[div rem udiv urem])
    return let(cls, "#{op} #{val(env, cls, 0.05)}, #{pick(DIVISORS)}") if @r.rand < 0.6

    by = let(cls, "and #{let(cls, "or #{val(env, cls)}, 1")}, 1048575")
    let(cls, "#{op} #{val(env, cls, 0.05)}, #{by}")
  end

  # memory that is allocated here, of a size that is known or not: a value goes through its end
  def allocation(env)
    size = @r.rand < 0.5 ? @r.rand(1..12) * 8 : let(@p, "add #{let(@p, "and #{val(env, @p)}, 120")}, 8")
    at = let(@p, "alloc#{pick([8, 16])} #{size}")
    put("storel #{val(env, "l")}, #{at}")
    last = let(@p, "sub #{let(@p, "add #{at}, #{size}")}, 8")
    put("storel #{val(env, "l")}, #{last}")
    let("l", "loadl #{at}")
  end

  def store(env)
    to = address(env)
    case @r.rand
    when 0...0.4 then put("store#{pick(%w[b h w])} #{val(env, "w")}, #{to}")
    when 0.4...0.85 then put("storel #{val(env, "l")}, #{to}")
    else put("store#{flat("d")} #{val(env, flat("d"))}, #{to}")
    end
  end

  # to an external function, or to one of the functions before this one (%dep bounds the depth)
  def call(env, cls)
    if @n.zero? || @r.rand < 0.5
      args = %w[w l d w l s w l w].map { |c| flat(c) }.map { |c| "#{c} #{val(env, c)}" }.join(", ")
      return [let(cls, "call $ext#{cls}(#{args})"), cls]
    end
    args = %w[w l d s w l].map { |c| flat(c) }.map { |c| "#{c} #{val(env, c)}" }.join(", ")
    [let("l", "call $f#{@r.rand(@n)}(#{args}, #{@p} %pm, w %dep1)"), "l"]
  end

  # variables in slots of their own, which only loads and stores use (promote.cpp makes temporaries of them): name, the store, the loads,
  # the class
  VARS = [["%vb", "storeb", %w[loadsb loadub], "w"], ["%vh", "storeh", %w[loadsh loaduh], "w"], ["%vw", "storew", %w[loadw loadw loadsw loaduw], "w"],
          ["%vl", "storel", %w[loadl], "l"], ["%vd", "stored", %w[loadd loadd loadl], "d"], ["%vs", "stores", %w[loads loads loadw], "s"]].freeze

  def variable(env)
    name, store, loads, cls = pick(@vars)
    return put("#{store} #{val(env, cls)}, #{name}") if @r.rand < 0.5

    load = pick(loads)
    as = case load
         when "loadl", "loadsw", "loaduw" then "l"
         when "loads", "loadd" then cls
         when "loadw" then "w"
         else pick(%w[w l])
         end
    env << [let(as, "#{load} #{name}"), as]
  end

  # objects of 24 bytes whose parts are stored, read and copied (promote.cpp makes temporaries of some parts; frame.cpp drops the stores that
  # nothing reads and gives objects a place together): some that are in use here only, and two that any place in the function uses
  def objects(env)
    here = Array.new(@r.rand(0..2)) { "%ob#{@objs += 1}" }
    here.each { |o| [0, 8, 16].each { |at| put("storel #{val(env, "l")}, #{part(o, at)}") } }
    all = here + (@held ? %w[%oh1 %oh2] : [])
    return if all.empty?

    @r.rand(2..7).times do
      o = pick(all)
      case @r.rand
      when 0...0.45
        size = pick([1, 2, 4, 8, 8, 8])
        put("store#{{1 => "b", 2 => "h", 4 => "w", 8 => "l"}[size]} #{val(env, size == 8 ? "l" : "w")}, #{part(o, @r.rand(24 / size) * size)}")
      when 0.45...0.6 then (all - [o]).sample(random: @r)&.then { |from| put("blit #{from}, #{o}, 24") }
      else
        op, cls, size = pick([%w[loadub w 1], %w[loadsb l 1], %w[loaduh w 2], %w[loadsh l 2], %w[loadw w 4], %w[loadsw l 4], *([%w[loadl l 8]] * 6)])
        env << [let(cls, "#{op} #{part(o, @r.rand(24 / size.to_i) * size.to_i)}"), cls]
      end
    end
  end

  def part(obj, at) = at.zero? ? obj : let(@p, "add #{obj}, #{at}")

  def instruction(env)
    return variable(env) if @vars && @r.rand < 0.2
    return objects(env) if @r.rand < 0.1

    if @r.rand < 0.15 && !@ia32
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
        return store(env) if @ia32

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
      when 0.89...0.94 then return store(env)
      when 0.94...0.95
        return store(env) if @ia32

        of, cls = pick(%w[s d]), "l"
        # (what a float out of the range becomes is up to the machine: il-c.rb has x86-64's)
        from = @x86 ? val(env, of) : let(of, "ultof #{let("l", "and #{val(env, "l")}, 1099511627775")}")
        let("l", "#{of}toui #{from}")
      when 0.95...0.96
        cls = "l"
        allocation(env)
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
      when 0...0.35 then branch(env, depth)
      when 0.35...0.65 then loop_(env, depth)
      when 0.65...0.75 then switch(env)
      when 0.75...0.95 then try(env)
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
      cls = flat(pick(%w[w w l l l d]))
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
    phis = Array.new(@r.rand(6)) { flat(pick(%w[w w l l l d s])) }.map { |c| [tmp, c, val(env, c)] }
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

  # Calls that may throw an int or a long ($thr does, by its argument, and so do the functions that call it) in a few
  # blocks with a landing pad: it catches one or both, or cleans up and resumes. It has the values from before those blocks and
  # what is in memory; so does what follows, but for a phi.
  def try(env)
    return put("storel #{val(env, "l")}, #{address(env)}") unless @pads

    pad, join = label, label
    inside = env.dup
    @r.rand(1..3).times do
      l = label
      put("jmp #{l}")
      @lines << l << "  ehunwind #{pad}"
      @r.rand(1..5).times do
        instruction(inside)
        put("call $thr(w #{val(inside, "w")})") if @r.rand < 0.5
      end
    end
    cls = pick(%w[w l d])
    from = ["#{block} #{val(inside, cls)}"]
    put("jmp #{join}")
    clauses = pick([[1], [2], [1, 2], [2, 1], []])
    @lines << pad << "  ehpad #{clauses.empty? ? 1 : @r.rand(2)} #{clauses.join(" ")}"
    e = env.dup
    exception, selector = let("l", "ehptr"), let("l", "ehsel")
    @r.rand(4).times { instruction(e) }
    resume = label
    at_resume = e.dup
    if clauses.empty?
      put("jmp #{resume}")
    else   # (the selector is that of a clause, or 0 for the cleanup)
      caught = label
      put("jnz #{let("w", "copy #{selector}")}, #{caught}, #{resume}")
      @lines << caught
      e << [let("l", "loadsw #{let("l", "call $__cxa_begin_catch(l #{exception})")}"), "l"] << [selector, "l"]
      put("call $__cxa_end_catch()")
      @r.rand(4).times { instruction(e) }
      if @r.rand < 0.8
        from << "#{block} #{val(e, cls)}"
        put("jmp #{join}")
      else
        put("ret #{val(e, "l")}")
      end
    end
    @lines << resume
    store(at_resume)
    put("call $_Unwind_Resume(l #{exception})")
    put("hlt")
    @lines << join
    env << [let(cls, "phi #{from.join(", ")}"), cls]
  end

  def switch(env)
    to = Array.new(@r.rand(2..6)) { label }
    join = label
    index = let("w", "and #{val(env, "w")}, 7")
    put("jtab #{index}, #{to.rotate(-1).join(", ")}")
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
    @lines = ["@s", *(["  ehtype 1 $_ZTIi", "  ehtype 2 $_ZTIl", "  ehnothrow $__cxa_begin_catch $__cxa_end_catch"] if @pads),
              "  %fr =#{@p} alloc16 256", "  %dep1 =w sub %dep, 1", "  %over =w cslew %dep, 0"]
    @vars = (@ia32 ? VARS.reject { |v| %w[%vd %vs].include?(v[0]) } : VARS if @r.rand < 0.5)
    @vars&.each { |v| @lines << "  #{v[0]} =#{@p} #{%w[l d].include?(v[3]) ? "alloc8 8" : "alloc4 4"}" }
    @objs = 0
    @held = @r.rand < 0.5
    objects = @lines.length
    @entry = @params.map(&:dup)
    8.times do
      cls = flat(pick(%w[w l l d]))
      @entry << [finite(let(cls, "#{pick(%w[add sub mul])} #{val(@entry, cls)}, #{val(@entry, cls)}"), cls), cls]
    end
    @lines.push("  jnz %over, @no, @go", "@no", "  ret %b", "@go")
    (0...256).step(8) { |o| put("storel #{o * 7919}, #{let(@p, "add %fr, #{o}", "%z#{o}")}") }
    env = @entry.dup
    %w[%oh1 %oh2].each { |o| [0, 8, 16].each { |at| put("storel #{val(env, "l")}, #{part(o, at)}") } } if @held
    @vars&.each { |v| put("#{v[1]} #{val(env, v[3])}, #{v[0]}") }
    body(env, pick([0, 1, 2, 2, 3]))
    @lines.insert(objects, *((1..@objs).map { |n| "%ob#{n}" } + (@held ? %w[%oh1 %oh2] : [])).map { |o| "  #{o} =#{@p} alloc8 24" })
    hash = "0"
    (env.last(14) + env.first(6)).each do |v, cls|
      v = let("w", "cast #{v}") if cls == "s"
      v = let("l", cls == "d" ? "cast #{v}" : "extuw #{v}") unless cls == "l"
      hash = let("l", "xor #{let("l", "mul #{hash}, 31")}, #{v}")
    end
    put("ret #{hash}")
    name = "(#{@params.map { |v, c| "#{c} #{v}" }.join(", ")}, #{@p} %pm, w %dep)"
    unless @pads
      return "function l $f#{@n}#{name} {\n#{@lines.join("\n")}\n}\n" \
             "export function l $catch#{@n}#{name} {\n@s\n  %r =l call $f#{@n}#{name}\n  ret %r\n}\n"
    end

    <<~IL
      function l $f#{@n}#{name} {
      #{@lines.join("\n")}
      }
      export function l $catch#{@n}#{name} {
      @s
        ehtype 1 0
        jmp @try
      @try
        ehunwind @pad
        %r =l call $f#{@n}#{name}
        ret %r
      @pad
        ehpad 0 1
        %p =l ehptr
        %q =l call $__cxa_begin_catch(l %p)
        %v =l loadsw %q
        call $__cxa_end_catch()
        ret %v
      }
    IL
  end

  THROW = <<~IL
    function $thr(w %x) {
    @s
      %k =w and %x, 3
      %no =w cnew %k, 1
      jnz %no, @no, @yes
    @no
      ret
    @yes
      %e =l call $__cxa_allocate_exception(l 8)
      %l =l extsw %x
      storel %l, %e
      %b =w and %x, 4
      jnz %b, @long, @int
    @int
      call $__cxa_throw(l %e, l $_ZTIi, l 0)
      hlt
    @long
      call $__cxa_throw(l %e, l $_ZTIl, l 0)
      hlt
    }
  IL

  def self.driver(count)
    <<~C
      #include <math.h>
      #include <stdio.h>
      #include <string.h>
      #define N #{count}
      typedef long fn(int, long, double, float, int, long, char *, int);
      extern fn #{Array.new(count) { |i| "catch#{i}" }.join(", ")};
      static fn *const f[N] = {#{Array.new(count) { |i| "catch#{i}" }.join(", ")}};
      char mem[512] __attribute__((aligned(16)));
      static unsigned long h;
      static int calls;
      static void mix(unsigned long x) { h = (h ^ x) * 0x100000001b3ul; }
      double find(double x) { return x - x == 0 ? x : 0; }
      float fins(float x) { return x - x == 0 ? x : 0; }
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
            static char pm[512];   // (il-c.rb: an address may be a word)
            for (int j = 0; j < 512; j++) mem[j] = j * 7 + i, pm[j] = j * 3 + k;
            h = 5, calls = 0;
            long r = f[i](k * 1000 - 17, k * 0x123456789l - 3, k * 1.5 - 2, k - .25f, -k * 77, i + k * 5, pm, 3);
            unsigned long m = 0;
            for (int j = 0; j < 512; j++) m = m * 31 + (unsigned char)mem[j] + (signed char)pm[j] * 17;
            printf("f%d.%d %lx %lx %lx\\n", i, k, r, h, m);
            fflush(stdout);
          }
        return 0;
      }
    C
  end
end

if $PROGRAM_NAME == __FILE__
  seed, count, prefix, arch = ARGV
  random = Random.new(seed.to_i)
  count = count.to_i
  il = (arch.to_s.start_with?("i386", "csky", "mips", "rv32") ? "" : Fuzz::THROW) + Array.new(count) { |i| Fuzz.new(random, i, arch).function }.join
  il.gsub!("(l %e, l $_ZTI", "(l %e, l extern $_ZTI") if arch.to_s.start_with?("arm64")   # (they are in a shared library, which the linker has to know, also for a PIE)
  File.write("#{prefix}.il", il)
  c = Fuzz.driver(count)
  # (the floats of the signatures are integers of their size)
  c = c.gsub("double c", "long c").gsub("float g", "int g").gsub("int, long, double, float", "int, long, long, int").gsub("bits(c)", "c").gsub("bits(g)", "g") if arch.to_s.start_with?("i386")
  File.write("#{prefix}.c", c)
end
