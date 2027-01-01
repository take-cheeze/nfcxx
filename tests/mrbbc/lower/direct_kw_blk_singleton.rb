module Svc
  def self.greet(who, prefix:, suffix: "!")
    "#{prefix} #{who}#{suffix}"
  end

  def self.run(x, &blk)
    blk ? blk.call(x) : x
  end
end

class Pair
  def initialize(a:, b: 2)
    @sum = a + b
  end
  def sum = @sum
end

err1 = begin
  Svc.greet("world", suffix: "?")
rescue ArgumentError
  :missing_kw
end

err2 = begin
  Pair.new(b: 5)
rescue ArgumentError
  :missing_init_kw
end

[Svc.greet("rb", prefix: "hi"), Svc.run(7) { |n| n * 3 }, Svc.run(9), Pair.new(a: 10, b: 20).sum, err1, err2]
