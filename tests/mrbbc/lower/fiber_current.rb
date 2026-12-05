root = Fiber.current
checks = [root.class == Fiber, root.alive?, root.equal?(Fiber.current)]
outer = nil
inner = nil
inner = Fiber.new do
  checks << Fiber.current.equal?(inner)
  checks << !Fiber.current.equal?(root)
  Fiber.yield(Fiber.current)
  checks << Fiber.current.equal?(inner)
  :inner_done
end
outer = Fiber.new do
  checks << Fiber.current.equal?(outer)
  checks << inner.resume.equal?(inner)
  checks << Fiber.current.equal?(outer)
  Fiber.yield(Fiber.current)
  30.times { [] }
  checks << (inner.resume == :inner_done)
  checks << Fiber.current.equal?(outer)
  :outer_done
end
checks << outer.resume.equal?(outer)
checks << Fiber.current.equal?(root)
30.times { [1, 2] }
checks << (outer.resume == :outer_done)
checks << !inner.alive?
checks << !outer.alive?
checks << root.alive?
checks << Fiber.current.equal?(root)
root_id = root.object_id
root = nil
30.times { [] }
checks << (Fiber.current.object_id == root_id)
checks
