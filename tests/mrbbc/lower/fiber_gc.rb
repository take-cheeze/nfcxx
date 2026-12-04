# Fibers that allocate while others are suspended: the values a suspended fiber's frames hold (locals, an iterator's
# array, a string being built) live across collections, and fibers that are dropped while suspended are freed.
def producer(tag)
  Fiber.new do
    acc = []
    s = ""
    20.times do |i|
      acc << "#{tag}-#{i}" * 2
      s += tag
      Fiber.yield [i, acc.size]
    end
    [acc.last, s.size, acc.map { |x| x.size }.inject { |a, b| a + b }]
  end
end

fs = [producer("a"), producer("bb"), producer("ccc")]
sums = [0, 0, 0]
20.times do
  fs.each_with_index do |f, k|
    v = f.resume
    sums[k] += v[0]
    junk = (1..30).map { |j| [j.to_s] * 3 }
    sums[k] += junk.size
  end
end
done = fs.map { |f| f.resume }
dropped = 0
200.times do |i|
  g = Fiber.new { |x| Fiber.yield([x] * 50); :never }
  dropped += g.resume(i).size
end
[sums, done, dropped, fs.map { |f| f.alive? }]
