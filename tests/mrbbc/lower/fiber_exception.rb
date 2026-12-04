# An error raised in a fiber ends it and is raised again by the resume that ran it; a rescue and an ensure in the fiber
# work across a yield; a fiber resumed in a fiber yields back to its own resumer.
class MyError < StandardError; end
def guarded(log)
  begin
    Fiber.yield :in_begin
    raise MyError, "inner"
  rescue MyError => e
    log << e.message
  ensure
    log << :ensure
  end
  Fiber.yield :after
  raise ArgumentError, "boom"
end

def try_resume(f)
  f.resume
rescue ArgumentError, FiberError => e
  [e.class, e.message]
end

log = []
f = Fiber.new { guarded(log) }
r = []
r << f.resume
r << f.resume
r << try_resume(f)
r << f.alive?
r << try_resume(f)
outer = Fiber.new do
  inner = Fiber.new { Fiber.yield :i1; :i2 }
  a = inner.resume
  Fiber.yield [:o1, a]
  b = inner.resume
  [:o2, b]
end
r << outer.resume
r << outer.resume
r << log
def try_yield
  Fiber.yield 1
rescue FiberError => e
  e.message
end
r << try_yield
self_resume = Fiber.new { self_resume.resume }
r << try_resume(self_resume)
fa = nil
fb = Fiber.new { try_resume(fa) }
fa = Fiber.new { fb.resume }
r << fa.resume
r
