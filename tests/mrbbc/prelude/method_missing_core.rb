# core methods and new in a program that has a method_missing
def t(n) = begin; p [n, yield]; rescue Exception => e; p [n, e.class, e.message]; end
class A
  class << self
    private :new
    def make(*a, **k, &b) = new(*a, **k, &b)
    def mk(a, b:, &c) = new(a, b: b, &c)
  end
  def initialize(a, b: 0, &c) = @v = [a, b, c&.call]
  attr_reader :v
end
class I
  attr_reader :v
  def initialize(n, c = nil, before:, after: 2, &block) = @v = [n, c, before, after, block&.call]
end
o = {before: 1}
b = proc { 7 }
t(1) { A.make(1, b: 2) { 3 }.v }
t(2) { A.mk(1, b: 2) { 3 }.v }
t(3) { A.make(1).v }
t(4) { I.new(1, nil, before: o[:before], after: 5, &b).v }
t(5) { I.new(1, before: 3) { 4 }.v }
t(6) { I.new(1, before: 3).v }
t(8) { a = [1, 2]; I.new(*a, **o, &b).v }
t(9) { Array.new(3) { |i| i * 2 } }
t(10) { Hash.new { |h, k| h[k] = 1 }[:a] }
t(11) { Class.new(I) { def z = 1 }.new(1, before: 2).z }
t(12) { Struct.new(:a, :b) { def s = a + b }.new(1, 2).s }
class MM; def method_missing(n, *a, **k, &b) = [n, a, k]; def respond_to_missing?(*) = true; end
class HM < Hash; def method_missing(n, *a, **k, &b) = [n, a, k]; end
t(20) { MM.new.foo(1, b: 2) }
t(22) { h = HM.new; h[1] = 2; [h.merge({3 => 4}, {5 => 6}), h.zork(1), h.replace({1 => 5})] }
class MM; undef_method :dup; undef_method :hash; end

