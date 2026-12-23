# No respond_to?, method_defined?, instance_methods or send of a computed name: the method lists a Symbol block's
# NoMethodError reads are the ones cut to the program's symbols (the whole mrbbc_core_methods is not linked)
class Counter
  attr_reader :count

  def initialize
    @count = 0
  end

  def bump
    @count += 1
  end
end
c = Counter.new
3.times { c.bump }
r = [c.count, [1, 2].map(&:to_s), [3, 4].inject(:+)]
# upcase is no method of an Integer; bit_length is one, which no Symbol block runs
begin
  [1].map(&:upcase)
rescue NoMethodError => e
  r << e.class
end
begin
  [1].map(&:bit_length)
rescue NotImplementedError => e
  r << e.class
end
p r
