module A
  LIMIT = 3
  def a; "a"; end
  def who; "A"; end
  def chain; ["A"]; end
end

module B
  include A
  def b; "b"; end
  def who; "B"; end
  def chain; ["B"] + super; end
end

module C
  def c; "c"; end
  def who; "C"; end
  def chain; ["C"] + super; end
end

class Root
  def chain; ["Root"]; end
end

class K < Root
  include C, B
  def chain; ["K"] + super; end
  def limit; LIMIT; end
end

module Helper
  def initialize(x, opts)
    @x = x
    @opts = opts
  end

  def describe
    "#{@x}:#{@opts.inspect}:#{self.class::KIND}"
  end
end

class Builder
  include Helper
  KIND = :builder
end

module Late
end

class UsesLate
  include Late
end

module Late
  def late; "late"; end
end

k = K.new
r = [k.a, k.b, k.c, k.who, k.chain, k.limit, K.ancestors]
r << Builder.new(1, [:x]).describe
r << UsesLate.new.late
r << K.include?(A) << B.include?(A) << A.include?(B) << k.is_a?(A)
r << (A === k) << (Root === k) << K.ancestors.include?(C)
r << UsesLate.include?(Late)
r
