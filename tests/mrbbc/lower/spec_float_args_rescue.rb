# Float arguments passed unboxed from a protected region: the call that passes a double is in a begin/rescue body, a
# rescue clause, an ensure clause, or a block of a method that has one; and in a block that has the begin/rescue itself,
# where the call is lowered into the region's function (the slot the doubles go in is that function's own). The same
# calls with an argument that is not a Float, and with a callee that raises, take the boxed way and the rescue clause.
def lerp(a, b, t) = a + (b - a) * t
def half(a) = a * 0.5
def boom(a)
  raise ArgumentError, "neg" if a < 0.0
  a * 2.0
end
def in_body(x)
  s = 0.0
  begin
    s += lerp(x, x + 1.0, 0.5)
    s += boom(x - 100.0)
  rescue ArgumentError
    s += half(x * 3.0)
  end
  s
end
def in_ensure(x)
  s = 0.0
  begin
    s += half(x + 1.0)
  ensure
    $ens += lerp(x, x * 2.0, 0.25)
  end
  s
end
def in_block(x)
  s = 0.0
  begin
    3.times { |i| s += lerp(s, s + 1.0, 0.5) + half(i * 1.5) }
    s += boom(-1.0)
  rescue ArgumentError => e
    [1.5, 2.5].each { |v| s += half(v * 2.0) }
  end
  s
end
def nested_blocks(x)
  s = 0.0
  begin
    2.times do |i|
      2.times do |j|
        y = i * 1.0 + j * 0.5
        y = half(y + 1.0)
        s += lerp(y, y + 2.0, 0.5)
      end
    end
  rescue StandardError
    s = -1.0
  ensure
    $ens += half(s)
  end
  s
end
def nested_regions(x)
  s = 0.0
  begin
    begin
      s += boom(x - 50.0)
    rescue ArgumentError
      s += lerp(x, x + 4.0, 0.5)
      s += boom(x - 60.0)
    end
  rescue ArgumentError
    s += half(x + s)
  end
  s
end
def reassigned(x)
  s = 0.0
  begin
    [0.5, 1.5].each do |v|
      x = half(x + v)
      s += lerp(x, v, 0.5)
    end
  rescue StandardError
    s = -1.0
  end
  s + x
end
# the begin/rescue is in the block: its body, its clause and its ensure are functions of their own
def block_rescue(x)
  s = 0.0
  [1.5, 2.5, -4.0].each do |v|
    begin
      s += half(v * 2.0)
      s += lerp(v, v + x, 0.5)
      s += boom(v + 1.0)
    rescue ArgumentError
      s += half(v - x)
    end
  end
  s
end
def block_ensure(x)
  s = 0.0
  [0.5, 1.5].each do |v|
    begin
      s += lerp(x, v * 4.0, 0.25)
    ensure
      $ens += half(v + x)
    end
  end
  s
end
def block_nested(x)
  s = 0.0
  2.times do |i|
    [0.25, -9.0].each do |v|
      begin
        begin
          s += boom(v * 2.0)
        rescue ArgumentError
          s += lerp(v, x, 0.5)
          s += boom(v + i * 1.0)
        ensure
          $ens += half(s * 0.125)
        end
      rescue ArgumentError
        s += half(x + i * 0.5)
      end
    end
  end
  s
end
def block_reassigned(x)
  s = 0.0
  [0.5, 1.5].each do |v|
    begin
      x = half(x + v)
      v = lerp(v, x, 0.5)
      s += half(v * 1.0)
    rescue StandardError
      s = -1.0
    end
  end
  s + x
end
# the argument is not always a Float: an Integer, then a String the callee's operator refuses (NoMethodError)
def block_mixed(vals)
  s = 0.0
  vals.each do |v|
    begin
      s += half(v)
      s += lerp(v, v, 0.5)
    rescue NoMethodError, TypeError
      s += half(100.0)
    end
  end
  s
end

$ens = 0.0
out = []
t = 0.0
i = 0
while i < 20
  f = i * 0.25
  t += in_body(f) + in_ensure(f) + in_block(f) + nested_blocks(f) + nested_regions(f) + reassigned(f)
  t += block_rescue(f) + block_ensure(f) + block_nested(f) + block_reassigned(f)
  t += block_mixed([f, 1.25, i, f * 2.0]) + block_mixed([0.5, "s", f])
  i += 1
end
out << t << $ens
out
