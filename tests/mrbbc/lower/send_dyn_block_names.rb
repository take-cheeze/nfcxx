# send(name, *args, &block) with a name known only at run time: an Array's iterators (map, select, reject, find, any?, all?, count, flat_map, filter_map, partition, each_with_index, each with a break) run in the runtime, a Hash's and a Range's through the lowered ones, and the zero-argument builtins by the runtime's table.
def fwd(a, name, *args, &block) = a.send(name, *args, &block)
r = [fwd([3, 1, 2], :map) { |x| x * 2 }, fwd([3, 1, 2], :select) { |x| x > 1 }, fwd([3, 1, 2], :reject) { |x| x > 1 },
     fwd([3, 1, 2], :find) { |x| x < 3 }, fwd([3, 1, 2], :any?) { |x| x > 2 }, fwd([3, 1, 2], :all?) { |x| x > 2 },
     fwd([3, 1, 2], :count) { |x| x.odd? }, fwd([[1], [2, 3]], :flat_map) { |x| x }, fwd([1, 2, 3], :filter_map) { |x| x * 2 if x > 1 },
     fwd([1, 2, 3], :partition) { |x| x.odd? }, fwd([1, 2], :each_with_index) { |x, i| x + i },
     fwd([[1, 2], [3, 4]], :map) { |a, b| a + b }, fwd({ a: 1 }, :map) { |k, v| [k, v] }, fwd({ a: 1 }, :select) { |k, v| v > 0 }.to_a,
     fwd((1..3), :map) { |x| x + 1 }, fwd([1, 2, 3], :each) { |x| break x * 10 if x == 2 },
     fwd([3, 1], :size), fwd([3, 1, 2], :sort), fwd("abc", :upcase), fwd([1, 2], :include?, 2)]
r
