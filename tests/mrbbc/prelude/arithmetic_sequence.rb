# Numeric#step, Range#step and Range#%: Enumerator::ArithmeticSequence, with the calls that CRuby refuses
def show(n); print n, ": "; begin; r = yield; p r; rescue NoMethodError, NotImplementedError, ArgumentError, TypeError, RangeError, ZeroDivisionError => e; puts "#{e.class}: #{e.message}"; end; end
show(1) { (1..5).step(2) }
show(2) { (1..5).step(2).to_a }
show(3) { (1..5).step(2).map { |x| x * 2 } }
show(4) { 1.step(10, 3) }
show(5) { 1.step(10, 3).to_a }
show(6) { 1.step(by: 2, to: 6) }
show(7) { 1.step(by: 2).first(3) }
show(8) { 1.0.step(2.0, 0.5) }
show(9) { (1.0..2.0).step(0.5) }
show(10) { (1..).step(3).first(2) }
show(11) { x = (1..10).step(3); [x.begin, x.end, x.step, x.exclude_end?, x.first, x.last, x.last(2), x.size, x == (1..10).step(3), x.hash == (1..10).step(3).hash, x.class] }
show(12) { (1..5).step(2).with_index.to_a }
show(13) { e = (1..5).step(2); [e.next, e.next, e.peek] }
show(14) { r = []; (1..5).step(2) { |x| r << x }; r }
show(15) { [1,2,3,4,5,6][(1..).step(2)] }
show(16) { [1,2,3,4,5,6][(..-1) % 3] }
show(17) { ("a".."e").step(2) }
show(18) { ("a".."e").step(2).to_a }
show(19) { (1..5) % 2 }
show(20) { (1..5).step(0) }
show(21) { 10.step(1, -3).to_a }
show(22) { ((1..5).step(2)).each_slice(2).to_a }
show(23) { (1..5).step(2).include?(3) }
show(24) { (1..5).step(2).is_a?(Enumerator) }
show(25) { (1...10).step(3).inspect }
show(26) { (1..10).step(3).reverse_each.to_a }
show(27) { 1.step }
show(28) { 1.step(3) }
show(29) { (1..5).step(2).sum }
show(30) { (1..5).step(2).lazy.map { |x| x + 1 }.first(2) }
show(31) { (Time.at(0)..Time.at(3)).step(1).map(&:to_i) }
show(32) { (1..5).step(-1).to_a }
show(33) { (1..5).step(2).each_with_index.map { |x, i| x * i } }
show(34) { (1..5).step(2).each_with_object([]) { |x, a| a << x } }
show(35) { (1..5).step(2).each { |x| x } }
show(36) { (1..5).step("a") }
show(37) { (1..3).step(0.5).to_a }
show(38) { (1..5).step(2).select(&:odd?).size }
show(39) { a, *b = *(1..5).step(2); [a, b] }
show(40) { [*(1..5).step(2), 9] }
show(41) { (1..5).step(2).to_a.each_slice(2).map(&:sum) }
show(42) { [10, 20].zip((1..5).step(2)) }
show(43) { r = []; for i in (1..5).step(2) do r << i end; r }
show(44) { 1.step(5, 2).size }
show(45) { 1.0.step(by: 0.5, to: 2).to_a }
show(46) { (1..6).step(2).min }
show(47) { case (1..5).step(2) when Enumerator then 1 else 2 end }
show(48) { (0..100).step(10).each_cons(2).first }
