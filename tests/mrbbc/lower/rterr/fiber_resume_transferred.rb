# resuming a fiber that transferred to the root
root = Fiber.current
f = Fiber.new { root.transfer(1) }
f.transfer
f.resume
