# Self-calls to Kernel/Object builtins when another class defines the same method name
class Other
  def raise(x)
    [:other_raise, x]
  end

  def require(x)
    [:other_require, x]
  end

  def format(a, b)
    [:other_format, a, b]
  end

  def proc
    [:other_proc, yield(3)]
  end

  def lambda
    [:other_lambda, yield(4)]
  end

  def method(x)
    [:other_method, x]
  end

  def send(x)
    [:other_send, x]
  end

  def new(x)
    [:other_new, x]
  end

  def test_other
    [raise(1), require("a"), format("x", 2), proc { |v| v * 2 }, lambda { |v| v * 3 }, method(:foo), send(:bar), new(9)]
  end
end

class Caller
  def initialize(v = 0)
    @v = v
  end

  def value
    @v
  end

  def greet(x)
    "hi #{x}"
  end

  def test_caller
    r1 = begin
      raise "boom"
    rescue RuntimeError => e
      e.message
    end
    r2 = require("nonexistent_feature_xyz")
    r3 = format("%s:%d", "n", 7)
    r4 = proc { |x| x + 1 }.call(5)
    r5 = lambda { |x| x + 2 }.call(5)
    r6 = method(:greet).call("world")
    r7 = send(:greet, "mrbbc")
    r8 = self.class.new(42).value
    [r1, r2, r3, r4, r5, r6, r7, r8]
  end
end

[Other.new.test_other, Caller.new.test_caller]
