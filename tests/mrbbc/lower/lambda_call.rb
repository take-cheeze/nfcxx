# Lambda literals and lambda { }: call and .() with arguments, a closure over a local, and a lambda that calls itself
# through a captured variable. Proc#[] is not lowered (not in this fixture).
sq = ->(x) { x * x }
add = lambda { |a, b| a + b }
base = 10
addb = ->(x) { x + base }
walk = nil
walk = ->(t) { t > 0 ? walk.call(t - 1) + 1 : 0 }
[sq.call(3), add.(2, 5), addb.call(1), walk.call(4)]
