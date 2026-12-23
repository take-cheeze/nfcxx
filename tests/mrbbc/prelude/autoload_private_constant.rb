# private_constant of a constant that only autoload has named, and reopened runtime modules
def t(n) = begin; p [n, yield]; rescue Exception => e; p [n, e.class, e.message]; end
module A
  autoload :B, File.expand_path("autoload/b.rb", __dir__)
  autoload "C", File.expand_path("autoload/c.rb", __dir__)
  private_constant :B, "C"
end
t(1) { module A; private_constant :Zork; end }
module A
  class B; def x = 1; end
  class C; end
  D = 4
  def self.b = [B.new.x, C.name]
end
t(2) { A::B }
t(3) { A::C }
t(4) { [A.b, A::D] }
module Process; def self.zork = 2; end
t(5) { [Process.zork, Process.pid > 0, Process.clock_gettime(Process::CLOCK_MONOTONIC) > 0] }
module ObjectSpace; def self.zork = 6; end
t(6) { ObjectSpace.zork }
module GC; def self.zork = 8; end
t(7) { [GC.zork, GC.start, GC.stat.class] }
module Math; def self.zork = 8; TAU = PI * 2; end
t(8) { [Math.zork, Math.sqrt(4), Math::TAU > 6] }
