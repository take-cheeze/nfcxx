# ancestors of the builtin classes, Enumerator's next_values, and Rational ** Float
def show(n); print n, ": "; begin; r = yield; p r; rescue NoMethodError, NotImplementedError, ArgumentError, TypeError, RangeError, StopIteration => e; puts "#{e.class}: #{e.message}"; end; end
show(1) { e = [4, 5].each_with_index; [e.next_values, e.peek_values, e.next, e.rewind.next] }
show(2) { e = [[1, 2], nil].each; [e.next_values, e.peek, e.peek_values, e.next_values, (e.next rescue 9)] }
show(3) { e = Enumerator.new { |y| y.yield; y.yield 1, 2; y << 3 }; [e.next, e.next, e.next] }
show(4) { e = {a: 1}.each; [e.next, e.rewind.next_values] }
show(5) { e = (1..5).step(2); [e.next, e.peek, e.next_values] }
show(6) { [Class.included_modules, Module.new.included_modules, Struct.included_modules, String.included_modules, Array.included_modules] }
class Ob; include Comparable; end
show(7) { [Ob.included_modules, Ob.new.singleton_class.included_modules] }
show(8) { [[1].each.chain([2]).class.ancestors.include?(Enumerator), Enumerator::Chain.new([1], [2]).to_a, ([1].each + [2]).lazy.map { |x| x + 1 }.to_a] }
show(9) { ([1].each + [2]).with_index.to_a rescue 1 }
show(10) { [1].each.chain([2]).is_a?(Enumerator) }
class MyS < String; include Enumerable; end
module Mx; end
class Array; include Mx; end
show(20) { [MyS.ancestors.first(4), Integer.ancestors.first(3), Hash.ancestors.first(3), Time.ancestors.first(2), Set.ancestors.first(2)] }
show(21) { [Array.ancestors.first(3), Class.new(Array).ancestors[1, 3], Range.ancestors] }
show(22) { [Rational(7, 2)**0.5, 2.0**Rational(1, 2), 4**Rational(1, 2), Rational(1, 4)**Rational(1, 2)] }
