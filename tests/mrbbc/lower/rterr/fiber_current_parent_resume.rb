root = Fiber.current
Fiber.new { root.resume }.resume
