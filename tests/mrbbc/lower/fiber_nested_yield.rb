# Fiber.yield from methods the fiber's block calls, several calls deep, and from blocks that the runtime's iterators
# (times, each, map) yield to: the fiber's whole stack is suspended and resumed. The PPU of optcarrot runs this way.
class PPU
  attr_reader :log
  def initialize
    @hclk = 0
    @target = 0
    @log = []
  end
  def wait_one_clock
    @hclk += 1
    Fiber.yield if @target <= @hclk
  end
  def scanline(n)
    3.times do |i|
      @log << [n, i]
      wait_one_clock
    end
  end
  def main_loop
    [10, 20].each { |n| scanline(n) }
    Fiber.yield true
  end
  def run(target)
    @target = target
    @fiber ||= Fiber.new do
      main_loop
      :done
    end
    @fiber.resume
  end
  def dispose
    raise 'PPU Fiber should have finished' unless @fiber.nil? || @fiber.resume == :done
    @fiber = nil
    :disposed
  end
end

def gen(n)
  Fiber.new do
    (1..n).map { |i| Fiber.yield(i * i) }
    :fin
  end
end

def deep(k)
  return Fiber.yield(k) if k == 0
  deep(k - 1) + 1
end

ppu = PPU.new
r = []
r << ppu.run(2)
r << ppu.run(4)
r << ppu.run(100)
r << ppu.dispose
r << ppu.log.size
sq = gen(4)
vals = []
5.times { vals << sq.resume(vals.size) }
r << vals
d = Fiber.new { deep(30) }
r << d.resume
r << d.resume(100)
r
