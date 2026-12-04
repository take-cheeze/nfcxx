class Cpu
  def self.poke_nop(addr, data) = nil
end
Cpu.method(:poke_nop).call(1)
