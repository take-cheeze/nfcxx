# Fiber.current: the root fiber outside every fiber (the same object at each call, alive), and the running fiber inside
# one (== and equal? to its Fiber, not to the root), through a method and a runtime iterator, and in nested fibers.
def here = Fiber.current

root = Fiber.current
r = []
r << (root == Fiber.current)
r << root.equal?(here)
r << root.alive?
r << root.class
f = nil
f = Fiber.new do |x|
  me = Fiber.current
  r << (me == f) << me.equal?(f) << (me == root) << (here == f)
  r << [1, 2].map { Fiber.current == f }
  g = Fiber.new { Fiber.yield(Fiber.current == f); Fiber.current }
  r << g.resume
  r << (g.resume == g)
  r << (Fiber.current == f)
  Fiber.yield x + 1
  Fiber.current
end
r << f.resume(1)
r << (f.resume == f)
r << f.alive?
r << (root == Fiber.current)
r << (Fiber.new { Fiber.current }.resume == root)
r << Fiber.new { Fiber.current }.resume.alive?
r
