#!/usr/bin/env ruby
# frozen_string_literal: true
#
# Random counted loops over arrays, for the vectorizer of tools/pathb-cg: `loops.rb SEED N` prints N functions (QBE IL) and a main that runs
# each for many lengths, starts and distances of the arrays, and prints a checksum of all memory and of the result. Integer sums, and
# floats that are only small integers: any order of a sum gives the same (-F). With `loops.rb SEED N exact` the floats are fractions and are
# divided too, so that each other order or a product that is not rounded shows. A NaN counts as one whatever its bits are.
# `loops.rb SEED N mixed`: loops with elements of several sizes and conversions, branches with stores and loads, steps of two, that count
# down, or that read an array backwards; floats as with exact, and sums of integers only (no -F). `loops.rb SEED N straight`: the same with a
# body of statements for elements side by side (a[i], a[i + 1] ...), which are vectors without a loop, and arrays that overlap by any distance.
# `loops.rb SEED N pixels`: elements of one and two bytes, the arithmetic of images on them (sums of neighbours, products with a rounding shift,
# divisions by constants, minima, maxima and clamps, as branches and masks), and floats with sqrt, fmin and fmax that become pixels again.
seed = Integer(ARGV[0])
count = Integer(ARGV[1])
STRAIGHT = ARGV[2] == "straight"
PIXELS = ARGV[2] == "pixels"
MIXED = ARGV[2] == "mixed" || STRAIGHT || PIXELS
EXACT = ARGV[2] == "exact" || MIXED

class Loop
  CMP = { w: %w[csltw csgtw cslew csgew ceqw cnew cultw cugew] }.freeze

  def initialize(rng, name)
    @r = rng
    @name = name
    @n = 0
    @out = []
  end

  def pick(*a) = a[@r.rand(a.size)]
  def fresh = "%t#{@n += 1}"

  def emit(c, op)
    t = fresh
    @out << "\t#{t} =#{c} #{op}"
    t
  end

  # an address of element i (+ off) of array k
  def address(k, off = 0)
    ix = @ic == "l" ? "%i" : emit("l", "#{@sign ? 'ext' : 'ext'}#{@sign ? 'sw' : 'uw'} %i")
    o = @r.rand(2).zero? ? emit("l", "mul #{ix}, #{@size}") : emit("l", "shl #{ix}, #{@size == 4 ? 2 : 3}")
    a = emit("l", "add %p#{k}, #{o}")
    off.zero? ? a : emit("l", "add #{a}, #{off * @size}")
  end

  def load(k, off) = emit(@c, "load#{@c == 'w' ? 'sw' : @c} #{address(k, off)}")
  def const = %w[s d].include?(@c) ? "#{@c}_#{EXACT ? pick(0.1, 3, -1.7, 1e-3, 0) : pick(1, 2, 3, -1, 0)}" : pick(0, 1, 3, -1, 7, 255, 65_537, 4096).to_s

  def leaf
    case @r.rand(10)
    when 0..4 then @vals.empty? ? load(0, 0) : pick(*@vals)
    when 5, 6 then const
    when 7 then "%x"
    else
      return pick(*@vals) if %w[s d].include?(@c) || (@c == "l" && @ic == "w")

      @ic == "w" || @c == "l" ? "%i" : emit("w", "copy %i")
    end
  end

  def step
    a = leaf
    b = leaf
    if %w[s d].include?(@c)
      return emit(@c, "#{pick('add', 'sub')} #{a}, #{b}") unless @r.rand(4).zero?

      return @r.rand(2).zero? ? emit(@c, "neg #{a}") : emit(@c, "#{EXACT ? pick('mul', 'div') : 'mul'} #{a}, #{EXACT ? b : const}")
    end
    case @r.rand(9)
    when 0..3 then emit(@c, "#{pick('add', 'sub', 'and', 'or', 'xor')} #{a}, #{b}")
    when 4 then emit(@c, "#{pick('shl', 'shr', @c == 'w' ? 'sar' : 'shr')} #{a}, #{@r.rand(@c == 'w' ? 32 : 64)}")
    when 5 then emit(@c, @c == "w" ? "mul #{a}, #{b}" : "add #{a}, #{b}")
    when 6 then emit(@c, "neg #{a}")
    else
      return emit(@c, "xor #{a}, #{b}") if @c == "l"

      t = emit("w", "#{pick(*CMP[:w])} #{a}, #{b}")
      return t if @r.rand(3).zero?

      branch(t)
    end
  end

  # a value chosen by a branch
  def branch(t)
    k = @n += 1
    a = leaf
    b = leaf
    @out << "\tjnz #{t}, @y#{k}, @n#{k}" << "@y#{k}"
    a = emit("w", "add #{a}, #{b}") if @r.rand(2).zero?
    @out << "\tjmp @j#{k}" << "@n#{k}"
    @out << "\tjmp @j#{k}" << "@j#{k}"
    v = fresh
    @out << "\t#{v} =w phi @y#{k} #{a}, @n#{k} #{b}"
    v
  end

  def function
    @c = pick("w", "w", "w", "s", "d", "l")
    @size = %w[w s].include?(@c) ? 4 : 8
    @ic = pick("w", "l")
    @sign = @r.rand(4) != 0
    @vals = []
    (1 + @r.rand(3)).times { @vals << load(@r.rand(3), pick(0, 0, 0, 0, 1, 2, 4, 5)) }
    @r.rand(6).times { @vals << step }
    if @r.rand(6).zero?   # more values at once than there are registers
      (12 + @r.rand(12)).times { @vals << step }
      @vals.shuffle(random: @r).each { |v| @vals[0] = emit(@c, "add #{@vals[0]}, #{v}") }
      @vals = [@vals[0]]
    end
    red = @r.rand(3).zero? ? pick("add", "add", *(%w[s d].include?(@c) ? [] : %w[and or xor sub])) : nil
    acc = red && emit(@c, "#{red} %acc, #{pick(*@vals)}")
    acc = emit(@c, "add #{acc}, #{pick(*@vals)}") if red == "add" && @r.rand(3).zero?
    stores = red ? @r.rand(2) : 1 + @r.rand(2)
    # (what is stored four elements on is read again and grows, and a sum of large floats is not the same in another order)
    far = red && !EXACT && %w[s d].include?(@c) ? 0 : 4
    stores.times { @out << "\tstore#{@c} #{pick(*@vals)}, #{address(@r.rand(3), pick(0, 0, 0, 1, far))}" }
    cc = pick(@sign ? "cslt" : "cult", @sign ? "cslt" : "cult", @sign ? "csle" : "cule") + @ic
    down = @r.rand(4).zero?
    test = down ? "%c =w #{cc.sub('lt', 'ge').sub('le', 'gt')} %i, %n\n\tjnz %c, @end, @body" : "%c =w #{cc} %i, %n\n\tjnz %c, @body, @end"
    <<~IL
      function l $#{@name}(l %p0, l %p1, l %p2, #{@ic} %from, #{@ic} %n, #{@c} %x) {
      @start
      	jmp @head
      @head
      	%i =#{@ic} phi @start %from, @latch %i2
      #{"\t%acc =#{@c} phi @start %x, @latch #{acc}\n" if red}	#{test}
      @body
      #{@out.join("\n")}
      	jmp @latch
      @latch
      	%i2 =#{@ic} add %i, 1
      	jmp @head
      @end
      #{case red && @c
        when "w" then "\t%r =l extsw %acc"
        when "l" then "\t%r =l copy %acc"
        when "s" then "\t%r =l stosi %acc"
        when "d" then "\t%r =l dtosi %acc"
        else "\t%r =l extsw 0"
        end}
      	%r2 =l add %r, #{@ic == 'l' ? '%i' : '%iw'}
      	ret %r2
      }
    IL
      .then { |s| @ic == "l" ? s : s.sub("\t%r2 =l", "\t%iw =l extsw %i\n\t%r2 =l") }
  end
  attr_reader :c, :ic
end

# A loop over ints (%p0 to %p2: all sizes), floats (%f0, %f1) and doubles (%d0, %d1).
class Mixed
  def initialize(rng, name)
    @r = rng
    @name = name
    @n = 0
    @out = []
  end
  attr_reader :ic, :down

  def pick(*a) = a[@r.rand(a.size)]
  def fresh = "%t#{@n += 1}"
  def one?(n) = @r.rand(n).zero?

  def emit(c, op)
    t = fresh
    @out << "\t#{t} =#{c} #{op}"
    t
  end

  def bytes(t) = { "b" => 1, "h" => 2, "w" => 4, "s" => 4, "l" => 8, "d" => 8 }[t]

  def address(t, scale: nil, off: nil)
    k = %w[s d].include?(t) ? "%#{t == 's' ? 'f' : 'd'}#{@r.rand(2)}" : "%p#{@r.rand(3)}"
    off ||= pick(0, 0, 0, 0, 1, 2, 4)
    scale ||= @twice && one?(3) ? 2 : 1
    if @ic == "w" && one?(3)   # (the C compiler's a[2 * i + 1]: extended behind the arithmetic)
      v = scale == 2 ? emit("w", "mul 2, %i") : "%i"
      v = emit("w", "add #{v}, #{off}") unless off.zero?
      return at(k, emit("l", "ext#{@sign ? 'sw' : 'uw'} #{v}"), bytes(t), 0)
    end
    ix = @ic == "l" ? "%i" : emit("l", "ext#{@sign ? 'sw' : 'uw'} %i")
    return at(k, ix, bytes(t) * scale, off * bytes(t)) unless @back && one?(4)

    at(k, ix, -bytes(t), 60 * bytes(t))
  end

  def at(k, ix, size, off)
    a = emit("l", "add #{k}, #{emit('l', "mul #{ix}, #{size}")}")
    off.zero? ? a : emit("l", "add #{a}, #{off}")
  end

  def load
    t = pick(*@types)
    a = address(t)
    case t
    when "b", "h" then keep("w", emit("w", "load#{pick('s', 'u')}#{t} #{a}"))
    when "w" then one?(4) && @types.include?("l") ? keep("l", emit("l", "load#{pick('s', 'u')}w #{a}")) : keep("w", emit("w", "loadw #{a}"))
    else keep(t, emit(t, "load#{t} #{a}"))
    end
  end

  def keep(c, v)
    (@vals[c] ||= []) << v
    v
  end

  def value(c)
    v = @vals[c]
    return pick(*v) if v && !v.empty? && !one?(5)
    return "%x" if c == "w" && one?(3)
    return "%i" if c == @ic && one?(3)

    %w[s d].include?(c) ? "#{c}_#{pick(0, 1, -1.5, 0.1, 3)}" : pick(0, 1, -1, 5, 255, 32_768, 70_000).to_s
  end

  def cmp
    c = pick(*@vals.keys)
    op = %w[s d].include?(c) ? pick("eq", "ne", "lt", "le", "gt", "ge", "o", "uo") : pick("eq", "ne", "slt", "sle", "sgt", "sge", "ult", "ule", "ugt", "uge")
    emit("w", "c#{op}#{c} #{value(c)}, #{value(c)}")
  end

  def step(depth)
    c = pick(*@vals.keys)
    case @r.rand(12)
    when 0, 1 then load
    when 2, 3, 4
      op = %w[s d].include?(c) ? pick("add", "sub", "mul", "div") : pick("add", "sub", "and", "or", "xor", *(c == "w" ? ["mul"] : []))
      keep(c, emit(c, "#{op} #{value(c)}, #{value(c)}"))
    when 5 then %w[s d].include?(c) ? keep(c, emit(c, "neg #{value(c)}")) : keep(c, emit(c, "#{pick('shl', 'shr', c == 'w' ? 'sar' : 'shr')} #{value(c)}, #{@r.rand(c == 'w' ? 32 : 64)}"))
    when 6, 7 then convert(c)
    when 8 then keep("w", cmp)
    else depth < 2 ? branch(depth) : load
    end
  end

  def convert(c)
    v = value(c)
    to = pick(*(@types.map { |t| %w[b h].include?(t) ? "w" : t }))
    case [c, to]
    in ["w", "l"] then keep("l", emit("l", "ext#{pick('sw', 'uw', 'sw', 'uw', 'sb', 'uh')} #{v}"))
    in ["l", "w"] then keep("w", emit("w", "copy #{v}")) if v.start_with?("%")
    in ["w", "s" | "d"] then keep(to, emit(to, "swtof #{v}"))
    in ["s" | "d", "w"] then keep("w", emit("w", "#{c}tosi #{v}"))
    in ["s", "d"] then keep("d", emit("d", "exts #{v}"))
    in ["d", "s"] then keep("s", emit("s", "truncd #{v}"))
    in ["w", "w"] then keep("w", emit("w", "ext#{pick('sb', 'ub', 'sh', 'uh')} #{v}"))
    else nil
    end
  end

  def store(a = nil, t = nil)
    t ||= pick(*@types)
    a ||= address(t, scale: 1)
    @out << "\tstore#{t} #{value(%w[b h].include?(t) ? 'w' : t)}, #{a}"
  end

  # both of two elements in turn
  def pair
    t = pick(*@types)
    k = %w[s d].include?(t) ? "%#{t == 's' ? 'f' : 'd'}0" : "%p0"
    ix = @ic == "l" ? "%i" : emit("l", "ext#{@sign ? 'sw' : 'uw'} %i")
    a = Array.new(2) { |j| at(k, ix, 2 * bytes(t), j * bytes(t)) }
    a.reverse! if one?(2)
    store(a[0], t)
    v = one?(2) ? emit(%w[b h].include?(t) ? "w" : t, "load#{%w[b h].include?(t) ? "u#{t}" : t} #{pick(*a)}") : nil   # (what is between the two)
    store(a[1], t)
    @out << "\tstore#{t} #{v}, #{address(t, scale: 1)}" if v
  end

  def branch(depth)
    k = @n += 1
    c = one?(5) ? value("w") : cmp
    @out << "\tjnz #{c.start_with?('%') ? c : '%x'}, @y#{k}, @n#{k}" << "@y#{k}"
    before = @vals.transform_values(&:dup)
    t = pick(*@types)
    same = one?(3) && @guards ? address(t, scale: 1) : nil   # (an address both sides store at)
    @out.insert(@out.rindex { |x| x.start_with?("\tjnz") }, *@out.slice!((@out.index("@y#{k}") + 1)..)) if same
    side = lambda do
      @r.rand(3).times { step(depth + 1) }
      store if @guards && one?(3)
      store(same, t) if same
      v = @vals.to_h { |cl, _| [cl, value(cl)] }
      @vals = before.transform_values(&:dup)
      v
    end
    a = side.call
    f1 = @out.reverse.find { |x| x.start_with?("@") }
    @out << "\tjmp @j#{k}" << "@n#{k}"
    b = side.call
    f2 = @out.reverse.find { |x| x.start_with?("@") }
    @out << "\tjmp @j#{k}" << "@j#{k}"
    before.keys.sample(1 + @r.rand(2), random: @r).each do |cl|
      v = fresh
      @out << "\t#{v} =#{cl} phi #{f1} #{a[cl]}, #{f2} #{b[cl]}"
      keep(cl, v)
    end
  end

  # the reduction, perhaps under a condition, or the largest of all
  def reduce
    c = pick(*(@vals.keys & %w[w l]))
    v = value(c)
    @red = c
    k = @n += 1
    if c == "w" && one?(3)
      t = emit("w", "c#{pick('slt', 'sgt', 'ult', 'ugt', 'sle', 'uge')}w #{v}, %acc")
      @out << "\tjnz #{t}, @y#{k}, @j#{k}" << "@y#{k}" << "\tjmp @j#{k}" << "@j#{k}"
      from = @out[0...-3].reverse.find { |x| x.start_with?("@") } || "@body"
      @out << "\t%acc2 =w phi #{from} %acc, @y#{k} #{v}"
    elsif one?(2)
      t = cmp
      from = @out.reverse.find { |x| x.start_with?("@") } || "@body"
      @out << "\tjnz #{t}, @y#{k}, @j#{k}" << "@y#{k}"
      s = emit(c, "#{pick('add', 'sub', 'xor', 'or', 'and')} %acc, #{v}")
      @out << "\tjmp @j#{k}" << "@j#{k}" << "\t%acc2 =#{c} phi #{from} %acc, @y#{k} #{s}"
    else
      @out << "\t%acc2 =#{c} #{pick('add', 'sub', 'xor', 'or', 'and')} %acc, #{v}"
    end
  end

  def function
    @types = pick(%w[w d], %w[w s d], %w[b w], %w[h w], %w[b h w s], %w[w l], %w[w l d], %w[s d], %w[b d], %w[h l], %w[w s], %w[w], %w[d], %w[s])
    @ic = pick("w", "l")
    @sign = !one?(4)
    @twice = one?(3)
    @back = one?(6)
    @down = one?(3)
    @guards = one?(3)
    @vals = {}
    (1 + @r.rand(3)).times { load }
    (1 + @r.rand(6)).times { step(0) }
    @red = nil
    reduce if one?(3) && @vals.keys.intersect?(%w[w l])
    if one?(5) then pair
    else (@red ? @r.rand(2) : 1 + @r.rand(2)).times { store }
    end
    by = one?(5) && (@sign || !@down) ? 2 : 1   # (an unsigned one would not end below 0)
    cc = @sign ? pick("sl", "sl", "sle")[1..] : "l"
    cc = "c#{@sign ? 's' : 'u'}#{cc.start_with?('le') ? 'le' : 'lt'}#{@ic}"
    cc = cc.tr("l", "g").sub(/g\z/, "l") if @down
    n = one?(3) ? "%n3" : "%n"
    <<~IL
      function l $#{@name}(l %p0, l %p1, l %p2, l %f0, l %f1, l %d0, l %d1, #{@ic} %from, #{@ic} %n, w %x) {
      @start
      	%xl =l extsw %x
      	jmp @head
      @head
      	%i =#{@ic} phi @start %from, @latch %i2
      #{"\t%acc =#{@red} phi @start #{@red == 'w' ? '%x' : '%xl'}, @latch %acc2\n" if @red}	#{"%n1 =#{@ic} add %n, 5\n\tjmp @head2\n@head2\n\t%n3 =#{@ic} sub %n1, 5\n\t" if n == '%n3'}%c =w #{cc} %i, #{n}
      	jnz %c, @body, @end
      @body
      #{@out.join("\n")}
      	jmp @latch
      @latch
      	%i2 =#{@ic} #{@down ? 'sub' : 'add'} %i, #{by}
      	jmp @head
      @end
      	%r =l #{@red == 'w' ? 'extsw %acc' : "copy #{@red ? '%acc' : 0}"}
      	%iw =l #{@ic == 'l' ? 'copy' : 'extsw'} %i
      	%r2 =l add %r, %iw
      	ret %r2
      }
    IL
  end
end

class Pixels < Mixed
  def neighbour(t = pick(*@types))
    k = %w[s d].include?(t) ? "%#{t == 's' ? 'f' : 'd'}#{@r.rand(2)}" : "%p#{pick(0, 1, 1, 2, 2)}"
    off = pick(0, 0, 1, 2, 3, -1, -2, -3)
    if @ic == "w" && one?(2)
      v = off.zero? ? "%i" : emit("w", "#{off.negative? ? 'sub' : 'add'} %i, #{off.abs}")
      a = at(k, emit("l", "extsw #{v}"), bytes(t), 0)
    else
      a = at(k, @ic == "l" ? "%i" : emit("l", "extsw %i"), bytes(t), off * bytes(t))
    end
    c = %w[b h].include?(t) ? "w" : t
    keep(c, emit(c, "load#{%w[b h].include?(t) ? "#{pick('u', 'u', 's')}#{t}" : t} #{a}"))
  end

  def narrowed(v) = one?(3) ? emit("w", "ext#{pick('sh', 'uh', 'sh', 'uh', 'ub', 'sb')} #{v}") : v

  def choice(c, a, b)
    k = @n += 1
    @out << "\tjnz #{c}, @y#{k}, @n#{k}" << "@y#{k}" << "\tjmp @j#{k}" << "@n#{k}" << "\tjmp @j#{k}" << "@j#{k}"
    v = fresh
    @out << "\t#{v} =w phi @y#{k} #{a}, @n#{k} #{b}"
    v
  end

  def pixel_step
    a = value("w")
    b = value("w")
    v =
      case @r.rand(14)
      when 0..2 then narrowed(emit("w", "#{pick('add', 'add', 'sub')} #{a}, #{b}"))
      when 3 then narrowed(emit("w", "mul #{a}, #{pick(2, 3, -1, -2, 7, 77, 151, 9362, 255, 40_000, 2, 5, b)}"))
      when 4   # (x * c + r) >> k
        x = one?(3) ? emit("w", "ext#{pick('uh', 'sh')} #{a}") : a
        p = emit("w", "mul #{x}, #{pick(9362, 77, 257, 65_535, 32_767, -5, -32_768, 66_000)}")
        p = emit("w", "add #{p}, #{pick(32_768, 32_768, 65_536, 98_304, 128, 1)}") unless one?(3)
        emit("w", "#{pick('sar', 'sar', 'shr')} #{p}, #{pick(16, 16, 17, 18, 20, 7, 8)}")
      when 5
        x = one?(3) ? a : emit("w", "ext#{pick('ub', 'uh', 'uh', 'sh')} #{a}")
        emit("w", "#{pick('udiv', 'div', 'udiv', 'urem', 'rem')} #{x}, #{pick(3, 5, 7, 9, 10, 25, 49, 100, 255, 641, 1000, 40_000, 8)}")
      when 6 then emit("w", "#{pick('sar', 'shr', 'shl')} #{a}, #{pick(1, 2, 4, 7, 8, 15, 16)}")
      when 7 then emit("w", "#{pick('and', 'or', 'xor')} #{a}, #{b}")
      when 8, 9   # the larger, the smaller, or something else
        c = emit("w", "c#{pick('slt', 'sgt', 'ult', 'ugt', 'sle', 'sge', 'ule', 'uge', 'eq')}w #{a}, #{b}")
        if one?(3)   # b ^ ((a ^ b) & -c)
          m = emit("w", "neg #{c}")
          emit("w", "xor #{b}, #{emit('w', "and #{emit('w', "xor #{a}, #{b}")}, #{m}")}")
        else choice(c, *(one?(4) ? [value("w"), b] : one?(2) ? [a, b] : [b, a]))
        end
      when 10, 11
        lo, hi = pick([0, 255], [0, 255], [-128, 127], [16, 235], [0, 65_535])
        x = choice(emit("w", "csltw #{a}, #{lo}"), lo, a)
        choice(emit("w", "csgtw #{x}, #{hi}"), hi, x)
      when 12 then emit("w", "ext#{pick('ub', 'sb', 'uh', 'sh')} #{a}")
      else return neighbour
      end
    keep("w", v)
  end

  # a value as a float, and back to a pixel
  def through(c)
    f = emit(c, "swtof #{value('w')}")
    suffix = c == "s" ? "f" : ""
    (1 + @r.rand(3)).times do
      f = case @r.rand(5)
          when 0 then emit(c, "mul #{f}, #{c}_#{pick(0.5, 1.7, 0.01)}")
          when 1 then emit(c, "add #{emit(c, "mul #{f}, #{f}")}, #{emit(c, "swtof #{value('w')}")}")
          when 2
            q = emit(c, "mul #{f}, #{f}")
            g = emit(c, "swtof #{value('w')}")
            q = emit(c, "add #{q}, #{emit(c, "mul #{g}, #{g}")}") if one?(2)
            emit(c, "call $sqrt#{suffix}(#{c} #{q})")
          when 3 then emit(c, "sub #{f}, #{emit(c, "swtof #{value('w')}")}")
          else emit(c, "add #{f}, #{c}_#{pick(0.5, 128, -16)}")
          end
    end
    lo, hi = pick([0, 255], [0, 254.5], [-128, 127])
    first = [%w[fmax fmin], [lo, hi]].transpose
    first.reverse! if one?(3)
    first.each do |n, k|
      if one?(3)   # a comparison and a phi
        t = @n += 1
        c1 = emit("w", "c#{n == 'fmax' ? 'lt' : 'gt'}#{c} #{f}, #{c}_#{k}")
        @out << "\tjnz #{c1}, @y#{t}, @n#{t}" << "@y#{t}" << "\tjmp @j#{t}" << "@n#{t}" << "\tjmp @j#{t}" << "@j#{t}"
        v = fresh
        @out << "\t#{v} =#{c} phi @y#{t} #{c}_#{k}, @n#{t} #{f}"
        f = v
      else f = emit(c, "call $#{n}#{suffix}(#{(one?(2) ? [f, "#{c}_#{k}"] : ["#{c}_#{k}", f]).map { |x| "#{c} #{x}" }.join(', ')})")
      end
    end
    f = emit("d", "exts #{f}") if c == "s" && one?(2)
    keep("w", emit("w", "#{c == 's' && @out.last.include?('exts') ? 'd' : c}tosi #{f}"))
  end

  def function
    @types = pick(%w[b], %w[b], %w[h], %w[b h], %w[b h], %w[b h w], %w[b w], %w[b s])
    @ic = pick("w", "l")
    @down = false
    @vals = {}
    (1 + @r.rand(9)).times { neighbour(pick(*(@types & %w[b h]))) }
    (1 + @r.rand(6)).times { pixel_step }
    through(pick("s", "s", "d")) if one?(4)
    (1 + @r.rand(2)).times { @out << "\tstore#{t = pick(*(@types & %w[b h w]))} #{value('w')}, #{at('%p0', @ic == 'l' ? '%i' : emit('l', 'extsw %i'), bytes(t), 0)}" }
    <<~IL
      function l $#{@name}(l %p0, l %p1, l %p2, l %f0, l %f1, l %d0, l %d1, #{@ic} %from, #{@ic} %n, w %x) {
      @start
      	jmp @head
      @head
      	%i =#{@ic} phi @start %from, @latch %i2
      	%c =w cslt#{@ic} %i, %n
      	jnz %c, @body, @end
      @body
      #{@out.join("\n")}
      	jmp @latch
      @latch
      	%i2 =#{@ic} add %i, 1
      	jmp @head
      @end
      	ret 0
      }
    IL
  end
end

class Straight < Mixed
  # element K + OFF of an array
  def element(t, arr, off)
    if @ic == "w"
      ix = @wrap && off != 0 ? emit("l", "extsw #{emit('w', "add %i, #{off}")}") : emit("l", "extsw %i")
      off = 0 if @wrap
    else
      ix = "%i"
    end
    at(arr, ix, bytes(t), off * bytes(t))
  end

  # an expression: what makes its value for lane K
  def tree(t, depth)
    fp = %w[s d].include?(t)
    k = depth.zero? ? 9 : @r.rand(10)
    case k
    when 0..3
      arr = "#{ { 's' => '%f', 'd' => '%d' }.fetch(t, '%p')}#{@r.rand(fp ? 2 : 3)}"
      off = pick(0, 0, 0, 1, 4, -1)
      odd = one?(30)
      ->(l) { emit(t, "load#{t} #{element(t, arr, off + (odd && l == 1 ? 0 : l))}") }
    when 4
      c = Array.new(4) { fp ? "#{t}_#{pick(0, 1, -1.5, 0.1, 3)}" : pick(0, 1, -1, 5, 70_000).to_s }
      c = [c[0]] * 4 if one?(2)
      ->(l) { c[l] }
    when 5 then ->(_) { { "w" => "%x", "l" => "%xl", "s" => "%xs", "d" => "%xd" }[t] }
    when 6
      a = tree(t, depth + 1)
      op = fp ? "neg %s" : pick("neg %s", "shl %s, 3", "shr %s, 7", t == "w" ? "sar %s, 5" : "shr %s, 40")
      ->(l) { emit(t, op.sub("%s") { a.(l) }) }
    else
      a = tree(t, depth + 1 + @r.rand(2))
      b = tree(t, depth + 1 + @r.rand(2))
      op = fp ? pick("add", "sub", "mul", "div") : pick("add", "sub", "and", "or", "xor", *(t == "w" ? ["mul"] : []))
      other = one?(30) ? "sub" : op
      ->(l) { emit(t, "#{l == 1 ? other : op} #{a.(l)}, #{b.(l)}") }
    end
  end

  def statements
    t = pick("w", "w", "s", "s", "l", "d")
    n = 16 / bytes(t)
    e = one?(8) ? tree(t, 5) : tree(t, 0)
    arr = "#{ { 's' => '%f', 'd' => '%d' }.fetch(t, '%p')}#{@r.rand(t =~ /[sd]/ ? 2 : 3)}"
    order = one?(4) ? (0...n).to_a.shuffle(random: @r) : (0...n).to_a
    off = pick(0, 0, 0, 1, 2)
    put = ->(l, v) { @out << "\tstore#{t} #{v}, #{element(t, arr, off + l)}" }
    if one?(3)
      v = order.map { |l| e.(l) }
      order.each_with_index { |l, j| put.(l, v[j]) }
    else
      j = one?(4) ? @r.rand(n) : n   # (a load between the stores, of one of the elements)
      v = nil
      order.each_with_index do |l, k|
        v = emit(t, "load#{t} #{element(t, arr.sub(/\d/, @r.rand(2).to_s), off + @r.rand(n))}") if k == j
        put.(l, e.(l))
      end
      put.(n + 4, v) if v
    end
  end

  def function
    @ic = pick("w", "l")
    @wrap = one?(2)
    @down = false
    (1 + @r.rand(3)).times { statements }
    <<~IL
      function l $#{@name}(l %p0, l %p1, l %p2, l %f0, l %f1, l %d0, l %d1, #{@ic} %from, #{@ic} %n, w %x) {
      @start
      	%xl =l extsw %x
      	%xs =s swtof %x
      	%xd =d swtof %x
      	jmp @head
      @head
      	%i =#{@ic} phi @start %from, @body %i2
      	%c =w cslt#{@ic} %i, %n
      	jnz %c, @body, @end
      @body
      #{@out.join("\n")}
      	%i2 =#{@ic} add %i, #{pick(1, 2, 4)}
      	jmp @head
      @end
      	ret 0
      }
    IL
  end
end

rng = Random.new(seed)
SIZE = MIXED ? 6144 : 2048
puts "data $buf = align 16 { z #{SIZE + 64} }", "data $fmt = { b \"%d %016lx\\n\", b 0 }"
loops = Array.new(count) do |k|
  l = (STRAIGHT ? Straight : PIXELS ? Pixels : MIXED ? Mixed : Loop).new(rng, "f#{k}")
  puts l.function
  l
end
# main fills the memory with small numbers, runs the loop, and mixes all of it into a checksum. The arrays: apart, the same, and at
# distances of a few elements.
loops.each_with_index do |l, k|
  if MIXED
    puts "function l $run#{k}() {", "@start", "\t%h0 =l copy 1469598103934665603"
    calls = [*(STRAIGHT ? [[64, 68, 80], [68, 64, 48], [96, 88, 99], [80, 100, 70]] : []), [64, 640, 1100], [64, 64, 640], [64, 72, 640], [96, 64, 76], [640, 1100, 704], [66, 65, 640]].flat_map do |o|
      [[0, 0], [0, 1], [0, 3], [0, 4], [0, 9], [3, 20], [1, 17], [5, 2], [0, 33], [2, 58]].map { |r| [o, l.down ? r.reverse : r] }
    end
    calls.each_with_index do |(o, (from, n)), c|
      puts "\tcall $fillm()"
      a = o.map(&:itself) + [2048 + (o[0] & -4), 2048 + (o[1] & -4), 4096 + (o[0] & -8), 4096 + (o[1] & -8)]
      a.each_with_index { |v, j| puts "\t%a#{c}_#{j} =l add $buf, #{v}" }
      puts "\t%r#{c} =l call $f#{k}(#{a.each_index.map { |j| "l %a#{c}_#{j}" }.join(', ')}, #{l.ic} #{from}, #{l.ic} #{n}, w #{c % 5 - 1})"
      puts "\tcall $canons(l 2048, l 4096)", "\tcall $canond(l 4096, l 6144)", "\t%h#{c + 1} =l call $mix(l %h#{c}, l %r#{c})"
    end
    puts "\tret %h#{calls.size}", "}"
    next
  end
  sz = %w[w s].include?(l.c) ? 4 : 8
  fill = { "w" => "storew %v", "l" => "storel %vl", "s" => "stores %vs", "d" => "stored %vd" }[l.c]
  calls = [[0, 40, 80], [0, 0, 40], [0, 1, 40], [2, 0, 3], [40, 80, 44]].flat_map do |o|
    [[0, 0], [0, 1], [0, 3], [0, 4], [0, 9], [3, 20], [1, 17], [5, 2], [0, 33], [2, 58]].map { |r| [o, r] }
  end
  puts "function l $run#{k}() {", "@start", "\t%h0 =l copy 1469598103934665603"
  calls.each_with_index do |(o, (from, n)), c|
    x = %w[s d].include?(l.c) ? "#{l.c}_#{c % 3}" : (c % 5 - 1).to_s
    puts "\tcall $fill#{l.c}()"
    o.each_with_index { |v, j| puts "\t%a#{c}_#{j} =l add $buf, #{(v + 1) * sz}" }
    puts "\t%r#{c} =l call $f#{k}(l %a#{c}_0, l %a#{c}_1, l %a#{c}_2, #{l.ic} #{from}, #{l.ic} #{n}, #{l.c} #{x})"
    puts "\tcall $canon#{l.c}(l 0, l 2048)" if %w[s d].include?(l.c)
    puts "\t%h#{c + 1} =l call $mix(l %h#{c}, l %r#{c})"
  end
  puts "\tret %h#{calls.size}", "}"
end
%w[w l s d].each do |c|
  sz = %w[w s].include?(c) ? 4 : 8
  conv = { "w" => "copy %v", "l" => "extsw %v", "s" => "swtof %v", "d" => "swtof %v" }[c]
  frac = EXACT && %w[s d].include?(c)
  puts <<~IL
    function $fill#{c}() {
    @start
    @l
    	%k =l phi @start 0, @l %k2
    	%s =l phi @start 12345, @l %s2
    	%s1 =l mul %s, 1103515245
    	%s2 =l add %s1, 12345
    	%s3 =l shr %s2, 16
    	%s4 =w copy %s3
    	%s5 =w and %s4, 31
    	%v =w sub %s5, 9
    	#{frac ? "%e0 =#{c} #{conv}\n\t%e =#{c} div %e0, #{c}_7" : "%e =#{c} #{conv}"}
    	%q =l mul %k, #{sz}
    	%a =l add $buf, %q
    	store#{c} %e, %a
    	%k2 =l add %k, 1
    	%t =w cultl %k2, #{2048 / sz}
    	jnz %t, @l, @end
    @end
    	ret
    }
  IL
end
if MIXED   # small numbers of all sizes, then floats and doubles
  puts <<~IL
    function $fillm() {
    @start
    @l
    	%k =l phi @start 0, @j %k2
    	%s =l phi @start 12345, @j %s2
    	%s1 =l mul %s, 1103515245
    	%s2 =l add %s1, 12345
    	%v0 =l shr %s2, 16
    	%v =w copy %v0
    	%b =w and %v, 255
    	%a =l add $buf, %k
    	%f =l add %a, 2048
    	%d =l add %a, 4096
    	%q =w and %v, 31
    	%e =w sub %q, 9
    	%es =s swtof %e
    	%e7 =s div %es, s_7
    	%ed =d swtof %e
    	%e9 =d div %ed, d_7
    	%k4 =l and %k, 4
    	storew %e, %a
    	stores %e7, %f
    	jnz %b, @m, @x
    @x
    	storew %v, %a
    @m
    	%w =w copy %k4
    	jnz %w, @j, @y
    @y
    	stored %e9, %d
    	jnz %q, @j, @z
    @z
    	storew 32896, %a
    @j
    	%k2 =l add %k, 4
    	%t =w cultl %k2, 2048
    	jnz %t, @l, @end
    @end
    	ret
    }
  IL
end
{ "s" => ["w", 4, 2_143_289_344], "d" => ["l", 8, 9_221_120_237_041_090_560] }.each do |c, (k, sz, nan)|
  puts <<~IL
    function $canon#{c}(l %from, l %to) {
    @start
    @l
    	%k =l phi @start %from, @j %k2
    	%a =l add $buf, %k
    	%v =#{c} load#{c} %a
    	%n =w cuo#{c} %v, %v
    	jnz %n, @n, @j
    @n
    	store#{k} #{nan}, %a
    @j
    	%k2 =l add %k, #{sz}
    	%t =w cultl %k2, %to
    	jnz %t, @l, @end
    @end
    	ret
    }
  IL
end
puts <<~IL
  function l $mix(l %h, l %r) {
  @start
  	%h0 =l xor %h, %r
  	%h9 =l mul %h0, 1099511628211
  @l
  	%k =l phi @start 0, @l %k2
  	%g =l phi @start %h9, @l %g2
  	%a =l add $buf, %k
  	%v =l loadl %a
  	%g0 =l xor %g, %v
  	%g1 =l mul %g0, 1099511628211
  	%g3 =l shr %g1, 29
  	%g2 =l xor %g1, %g3
  	%k2 =l add %k, 8
  	%t =w cultl %k2, #{SIZE}
  	jnz %t, @l, @end
  @end
  	ret %g2
  }
  export function w $main() {
  @start
  #{Array.new(count) { |k| "\t%r#{k} =l call $run#{k}()\n\t%z#{k} =w call $printf(l $fmt, ..., w #{k}, l %r#{k})" }.join("\n")}
  	ret 0
  }
IL
