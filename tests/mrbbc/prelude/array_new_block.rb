# Array.new(size) with a block, in a program that defines a `new` of its own: a literal block, one with a break, one that is
# passed on, and one beside an Enumerator.new(size) { }.
class Other
  def self.new(a = 1) = super()
end
p Other.new.class
p Array.new(3) { |i| "a" + i.to_s }
p Array.new(3) { it * 2 }
y = 4
p Array.new(3) { |i| y += i }
p Array.new(3) { |i| break :b if i == 1; i }
def m(&b) = Array.new(2, &b)
p m { |i| i + y }, m
p Array.new(2, &:to_s), Array.new([1, 2])
class Foo
  def self.make(n) = Array.new(n) { |i| yield i }
end
p Foo.make(3) { |x| x * x }
p Enumerator.new(3) { |z| z << 1; z << 2 }.to_a, Enumerator.new(3) { |z| z << 1 }.size
p "abc".gsub(/[ab]/, "a" => "1", "b" => "2")
