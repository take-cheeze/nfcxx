# Fiber[] and Fiber[]=: fiber storage (Ruby 3.2); a new fiber starts with a copy of its creator's storage
Fiber[:fs_a] = 1
r = [Fiber.respond_to?(:[]), Fiber.respond_to?(:[]=), Fiber[:fs_a], Fiber[:fs_none]]
f = Fiber.new do
  r << Fiber[:fs_a]
  Fiber[:fs_a] = 2
  Fiber[:fs_b] = 3
  r << Fiber[:fs_a]
  Fiber.yield
  r << Fiber[:fs_a]
  :done
end
Fiber[:fs_a] = 10
f.resume
r << Fiber[:fs_a] << Fiber[:fs_b]
f.resume
r << (Fiber[:fs_a] = 7)
r << begin; Fiber['str']; rescue TypeError => e; e.message; end
r << Fiber.new { Fiber[:fs_a] }.resume
r
