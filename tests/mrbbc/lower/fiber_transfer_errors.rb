# mruby's FiberErrors around transfer: resuming a transferred fiber, transferring to a fiber that resumed another, to a
# dead one, resuming the root (the current fiber, or one that resumed), a yield in a fiber that a transfer entered, and an
# error in such a fiber, which is raised in the root.
root = Fiber.current
def err
  yield
rescue FiberError, ArgumentError, RuntimeError => e
  [e.class, e.message]
end

r = []
h = Fiber.new { root.transfer(:h1); :h2 }
r << h.transfer
r << err { h.resume }
r << h.transfer
r << err { h.transfer }
r << err { h.resume }
r << err { root.resume }
r << Fiber.new { err { root.resume } }.resume
r << Fiber.new { err { root.transfer } }.resume
a = Fiber.new do
  b = Fiber.new { r << err { a.transfer }; Fiber.yield 7; 8 }
  [b.resume, b.resume]
end
r << a.resume
r << Fiber.new { err { Fiber.yield 1 } }.transfer
s = Fiber.new { Fiber.yield(1); err { Fiber.yield(2) } }
r << s.resume
r << s.transfer
r << err { Fiber.new { raise "boom" }.transfer }
g = Fiber.new { raise ArgumentError, "from g" }
k = Fiber.new { g.transfer; :k }
r << err { k.resume }
r << [g.alive?, k.alive?]
r << err { Fiber.yield }
r
