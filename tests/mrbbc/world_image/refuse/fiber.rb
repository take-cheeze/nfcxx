# refused: a native handle
class G
  def run(x) = puts(x)
end
F = Fiber.new { 1 }
G.new.run(1)
