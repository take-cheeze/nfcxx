# Integer & | ^ with a Float operand is CRuby's TypeError (the .want; mruby 4.0 reads the Float's bits as an Integer)
def r
  p yield
rescue Exception => e
  puts "#{e.class}: #{e.message}"
end
class A
  def initialize(i, f) = (@i, @f = i, f)
  def run
    r { @i & @f }
    r { @i | @f }
    r { @i ^ @f }
    r { @f & @i }
    r { @i & 2.0 }
    r { 5 & 2.0 }
    r { 5 | 2.5 }
    r { x = 5; x &= 2.0; x }
    r { n = 0; while n < 3; n += 1; n = n & 1.5; end; n }
    r { [6, 3.0].inject(:&) }
    r { [6, 3.0].reduce(0) { |a, b| a | b } }
    r { (1 << 70) & @f }
    r { @f & (1 << 70) }
    r { @i & Float::NAN }
  end
end
A.new(5, 2.0).run
A.new(-7, 0.5).run
p :done
