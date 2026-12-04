class Cpu
  def peek(addr) = addr
end
cpu = Cpu.new
fetch = [cpu.method(:peek)]
fetch << cpu.method(:poke)
fetch
