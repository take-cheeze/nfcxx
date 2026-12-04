# an error the fiber does not rescue leaves through the resume, and the program ends with it
def work(n)
  Fiber.yield n
  raise "fiber failed at #{n}"
end
f = Fiber.new { work(3) }
f.resume
f.resume
