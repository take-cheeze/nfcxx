#!/usr/bin/env ruby
# frozen_string_literal: true
#
# Random counted loops over arrays, for the vectorizer of tools/pathb-cg: `loops.rb SEED N` prints N functions (QBE IL) and a main that runs
# each for many lengths, starts and distances of the arrays, and prints a checksum of all memory and of the result. Integer sums, and
# floats that are only small integers: any order of a sum gives the same (-F). With `loops.rb SEED N exact` the floats are fractions and are
# divided too, so that each other order or a product that is not rounded shows. A NaN counts as one whatever its bits are.
seed = Integer(ARGV[0])
count = Integer(ARGV[1])
EXACT = ARGV[2] == "exact"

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
    stores.times { @out << "\tstore#{@c} #{pick(*@vals)}, #{address(@r.rand(3), pick(0, 0, 0, 1, 4))}" }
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

rng = Random.new(seed)
puts "data $buf = align 16 { z 2048 }", "data $fmt = { b \"%d %016lx\\n\", b 0 }"
loops = Array.new(count) do |k|
  l = Loop.new(rng, "f#{k}")
  puts l.function
  l
end
# main fills the memory with small numbers, runs the loop, and mixes all of it into a checksum. The arrays: apart, the same, and at
# distances of a few elements.
loops.each_with_index do |l, k|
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
    puts "\tcall $canon#{l.c}()" if %w[s d].include?(l.c)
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
{ "s" => ["w", 4, 2_143_289_344], "d" => ["l", 8, 9_221_120_237_041_090_560] }.each do |c, (k, sz, nan)|
  puts <<~IL
    function $canon#{c}() {
    @start
    @l
    	%k =l phi @start 0, @j %k2
    	%a =l add $buf, %k
    	%v =#{c} load#{c} %a
    	%n =w cuo#{c} %v, %v
    	jnz %n, @n, @j
    @n
    	store#{k} #{nan}, %a
    @j
    	%k2 =l add %k, #{sz}
    	%t =w cultl %k2, 2048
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
  	%t =w cultl %k2, 2048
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
