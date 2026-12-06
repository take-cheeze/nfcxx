# Kernel#rand, Random.rand, Array#sample and shuffle of the default (unseeded) generator: only properties that hold for any
# random value (ranges, sizes, membership)
a = [3, 1, 4, 1, 5, 9, 2, 6]
r = []
f = rand
r << f.class << (f >= 0.0 && f < 1.0)
r << Array.new(50) { rand(6) }.all? { |x| x >= 0 && x < 6 }
r << Array.new(50) { rand(10..12) }.all? { |x| x >= 10 && x <= 12 }
r << Array.new(50) { Random.rand(3) }.all? { |x| [0, 1, 2].include?(x) }
r << (rand(1.0)).class << Random.rand.class << rand(-3).between?(0, 2)
r << a.include?(a.sample) << [].sample << a.sample(3).size << a.sample(20).sort << a.sample(3).all? { |x| a.include?(x) }
s = a.shuffle
r << s.sort << s.size << a << a.shuffle(random: Random).sort
g = Random.new
r << g.seed.is_a?(Integer) << (g.rand(5) < 5)
r
