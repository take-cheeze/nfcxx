# a fiber transfers to the root, which resumed it
root = Fiber.current
Fiber.new { root.transfer }.resume
