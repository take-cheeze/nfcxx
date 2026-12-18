# send(name, &block) of sort_by, group_by, min_by and max_by on an Array (the runtime's iterators), and a Range's map (lowered).
def fwd(a, name, *args, &block) = a.send(name, *args, &block)
r = [fwd([3, 1, 2], :sort_by) { |x| -x }, fwd(%w[bb a ccc], :sort_by) { |x| x.size }, fwd([1, 2, 3, 4, 5], :group_by) { |x| x % 3 }.to_a,
     fwd(%w[bb a ccc], :min_by) { |x| x.size }, fwd(%w[bb a ccc], :max_by) { |x| x.size }, fwd([], :max_by) { |x| x }, fwd([[2, :b], [1, :a]], :sort_by) { |k, _| k },
     fwd([3, 1, 2], :sort_by) { |x| x.to_f }, fwd((1..4), :map) { |x| x * x }]
r
