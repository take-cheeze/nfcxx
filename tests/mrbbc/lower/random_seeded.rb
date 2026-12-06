# A seeded Random and Kernel#srand give CRuby's MT19937 numbers (CRuby's run: the pinned mruby's generator is another):
# rand of an Integer, a Float, an Integer Range, none; seeds of one and two 32-bit words, 0 and negative ones;
# Array#shuffle, shuffle! and sample (none, 1, 2, 3, up to 10, and more) with random:
r = []
g = Random.new(42)
r << Array.new(10) { g.rand(100) } << g.rand << g.seed
g = Random.new(9)
r << g.rand(1.5) << g.rand(3..9) << g.rand(1...4) << g.rand(2**40)
r << Random.new(0).rand(1000) << Random.new(-7).rand(1000) << Random.new(2**32).rand(1000) << Random.new(2**40 + 5).rand(1000)
r << Random.new(2**33).rand(1000) << Random.new(2**32 + 1).rand(1000)
r << [1, 2, 3, 4, 5, 6, 7, 8].shuffle(random: Random.new(3))
a = (1..20).to_a
r << a.sample(random: Random.new(5)) << a.sample(2, random: Random.new(5)) << a.sample(3, random: Random.new(5))
r << a.sample(7, random: Random.new(5)) << (1..30).to_a.sample(15, random: Random.new(5)) << a.sample(0, random: Random.new(5))
r << a.sample(30, random: Random.new(6)).sort == a
b = [1, 2, 3, 4, 5]
r << b.shuffle!(random: Random.new(11)) << b
srand(1234)
x = [rand(100), rand, rand(1..6), rand(-10)]
old = srand(1234)
r << old << x << [rand(100), rand, rand(1..6), rand(-10)] << Random.rand(10)
srand(77)
r << [3, 4, 5].sample << [3, 4, 5].shuffle << rand(0)
r
