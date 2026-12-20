def sel(a, *args, &block) = a.select!(*args, &block)
def kif(h, *args, &block) = h.keep_if(*args, &block)
a = [1, 2, 3, 4, 5, 6]
sel(a) { |x| x.even? }
h = {a: 1, b: 2}
kif(h) { |_, v| v > 1 }
err = begin; sel([1], 7) { true }; rescue ArgumentError => e; e.message; end
[a, h.to_a, [1, 3, 5, 7, 9].bsearch_index { |x| x >= 6 }, [1, 3, 5].bsearch_index { |x| x >= 9 }, [1, 3, 5].bsearch_index { |x| 3 <=> x }, err]
