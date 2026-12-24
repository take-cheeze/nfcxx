# The messages of builtin errors, and results where an error was raised before
$got = []
def t
  $got << yield
rescue Exception => e
  $got << "#{e.message} (#{e.class})"
end
def nb = yield
def two(a, b) = [a, b]
a = [1]
h = {}
o = Object.new
t { nb }
t { [1,2][-3] = 1 }
t { a[-3] = 1 }
t { a.insert(-4, 1) }
t { a.fill(0, -4) }
t { a[-3, 1] = 2 }
t { a[(-3..1)] = 2 }
t { k = Fiber.new { 1 }; k.transfer; k.transfer }
t { k = Fiber.new { 1 }; k.transfer; k.resume }
t { 1.is_a?(1) }
t { 1.instance_of?(1) }
t { 1.kind_of?("s") }
t { raise 1 }
t { raise Integer }
t { sleep(-1) }
t { "a" < nil }
t { "a" < 1 }
t { "a" >= :b }
t { :a < nil }
t { :a < 1 }
t { "abc"[Float::INFINITY] }
t { "abc"[Float::NAN] }
t { "abc"[1e30] }
t { [1][1e30] }
t { 1 << Float::NAN }
t { 1 >> Float::INFINITY }
t { [1].fetch }
t { {a: 1}.fetch }
t { {a: 1}.fetch(1,2,3) }
t { [1].dig(0, 1) }
t { {a: 1}.dig(:a, 1) }
t { {a: "s"}.dig(:a, 1) }
t { Class.new(1) }
t { Class.new(Comparable) }
t { [[1, 2], [1, 3]].max_by { |x| x } }
t { [[1, 2], [1, 3]].min_by { |x| x } }
t { [[1, 2], [0, 3]].minmax_by { |x| x } }
t { [[2, 2], [1, 3]].sort_by { |x| x } }
t { [nil, 1].max_by { |x| x } }
t { [1].drop(-1) }
t { [1].take(-1) }
t { [1].first(-1) }
t { [1].sample(-1) }
t { [1].cycle("a") { } }
t { 5.clamp(3, 1) }
t { [3,1].sum("") }
t { Integer("z") }
t { Float("") }
t { Struct.new(:a).new(1, 2) }
t { Comparable.new }
t { [1, 2].first("a") }
t { {}.fetch(:zz) }
t { {"a" => 1}.fetch("b") }
t { :a.to_proc.call }
t { nil <=> nil }
t { [nil,nil].max }
t { [nil,nil].min }
t { [nil,nil].sort }
t { [true,true].max }
t { [nil,nil].minmax }
t { [o,o].max.equal?(o) }
t { nil <=> 1 }
t { [o,o].sort.size }
t { two(1, 2, **{}) }
t { two(1, 2, **h) }
t { two(1, **h) }
t { 5 >> (1 << 70) }
t { -5 >> (1 << 70) }
t { 5 << -(1 << 70) }
t { 0 << (1 << 70) }
f = Fiber.new { f.resume }
t { f.resume }
t { f.resume }
g = Fiber.new { Fiber.new { g.resume }.resume }
class C
  def a; end
end
module M
  def a; end
end
C.freeze
M.freeze
begin
  class C; def b; end; end
rescue => e
  $got << "#{e.message} (#{e.class})"
end
begin
  module M; def b; end; end
rescue => e
  $got << "#{e.message} (#{e.class})"
end
begin
  class C; alias c a; end
rescue => e
  $got << "#{e.message} (#{e.class})"
end
t { def C.x; end }
t { def M.x; end }
t { C::X = 1 }
t { C.define_method(:q) { } }
t { C.define_singleton_method(:q) { } }
begin
  class C; attr_reader :zz; end
rescue => e
  $got << "#{e.message} (#{e.class})"
end
t { C.instance_variable_set(:@a, 1) }
t { C.class_variable_set(:@@a, 1) }
begin
  class C; include Comparable; end
rescue => e
  $got << "#{e.message} (#{e.class})"
end
begin
  class C; private :a; end
rescue => e
  $got << "#{e.message} (#{e.class})"
end
t { C.send(:remove_method, :a) }
$got
