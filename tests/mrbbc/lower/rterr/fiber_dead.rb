# resuming a fiber whose block has returned
f = Fiber.new { 1 }
f.resume
f.resume
