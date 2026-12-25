# the constant Enumerator, Enumerator.new with a yielder, and its external and internal iteration
p defined?(::Enumerator), Enumerator::Yielder, Enumerator.ancestors.include?(Enumerable)
class Holder
  Enumerator = Enumerable::Enumerator unless defined?(::Enumerator)
  def kind(value)
    case value
    when Enumerator then :enumerator
    when Enumerator::Lazy then :lazy
    else :other
    end
  end
  def each_name
    return to_enum(:each_name) unless block_given?
    yield "a"
    yield "b"
  end
end
holder = Holder.new
p holder.kind(holder.each_name), holder.kind([1].lazy), holder.kind([1])

three = Enumerator.new { |y| y << 1 << 2; y.yield 3 }
p three.next, three.peek, three.next, three.next
begin
  three.next
rescue StopIteration
  p :stopped
end
p three.rewind.next, three.to_a, three.map { |x| x * 2 }, three.include?(2), three.size
p three.with_index.to_a, three.each_slice(2).to_a, three.lazy.map { |x| x + 1 }.first(2)

fib = Enumerator.new do |y|
  a, b = 0, 1
  loop { y << a; a, b = b, a + b }
end
p fib.take(8), fib.first, fib.lazy.select(&:even?).first(4), fib.find { |x| x > 50 }

pairs = Enumerator.new(2) { |y| y.yield :a, 1; y.yield :b, 2 }
p pairs.size, pairs.to_h, pairs.map { |name, value| [value, name] }
p Enumerator.new(-> { 40 + 2 }) { |y| y << 1 }.size
def each_of(list) = Enumerator.new { |y| list.each(&y) }
p each_of([4, 5]).to_a
begin
  Enumerator.new
rescue ArgumentError => e
  p e.class
end
