# an error in a fiber that a transfer entered ends the program from the root
f = Fiber.new { |x| raise ArgumentError, "bad #{x}" }
f.transfer(3)
