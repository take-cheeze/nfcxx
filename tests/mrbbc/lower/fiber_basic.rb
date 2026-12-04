# Fiber.new, resume with arguments, Fiber.yield with none, one and several values, alive?, and the block's value as the
# last resume's result
f = Fiber.new do |a, b|
  x = Fiber.yield(a + b)
  y = Fiber.yield
  z = Fiber.yield x, y
  [:end, z]
end
r = []
r << f.alive?
r << f.resume(1, 2)
r << f.resume(10)
r << f.resume
r << f.resume(7)
r << f.alive?
g = Fiber.new { |*xs| xs.size }
r << g.resume(1, 2, 3)
h = Fiber.new { |p, q| [p, q] }
r << h.resume([4, 5])
e = Fiber.new { }
r << e.resume
r << e.alive?
r << f.class
r
