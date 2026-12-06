# A block's own block parameter (&b): the block that `pr.call(args) { ... }` hands it, nil for a yield or an iterator, which
# give none; it is read, kept and called as any value, and a break out of the handed block ends the call.
def keep(&b) = b

captured = []
pr = keep { |x, &b| b ? b.call(x * 2) : [:none, x] }
twice = keep { |*, **, &blk| captured << blk; captured.size }
wrap = keep { |x, &b| [1, 2].map { |y| b.call(x + y) } }

a = pr.call(5) { |v| v + 1 }
b = pr.call(7)
c = [3].map { |x| pr.call(x) }
twice.call(1) { :first }
twice.call(2, 4) { :second }
twice.call(3)
d = captured.map { |blk| blk ? blk.call : nil }
e = wrap.call(10) { |v| v * 100 }
f = wrap.call(10) { |v| break :stopped if v > 10; v }
g = keep { |&b| b }.call
[a, b, c, d, e, f, g]
