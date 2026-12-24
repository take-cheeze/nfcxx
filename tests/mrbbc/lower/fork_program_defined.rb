# The program's own fork, IO.pipe, Process.fork and Marshal win over the runtime's: a call is bound to the runtime's
# only where the name is the core's in this program.
def fork = block_given? ? [:own_fork, yield] : :own_fork
class Worker
  def fork(n = 0) = [:worker, n]
  def go = [fork, fork(2)]
end
module Process
  def self.fork = :reopened
end
class IO
  def self.pipe = [:own, :pipe]
end
module Tools
  module Marshal
    def self.dump(v) = [:own_dump, v]
    def self.load(v) = [:own_load, v]
  end
  module Process
    def self.fork = :own_process
  end
  def self.go = [Marshal.dump(1), Marshal.load(2), Process.fork, ::Marshal.load(::Marshal.dump(3))]
end
other = Object.new
def other.dump(v) = [:other, v]
one = other.respond_to?(:dump)
[fork, fork { 1 }, Worker.new.go, IO.pipe, Tools.go, (one ? other : Marshal).dump(4),
 Process.fork, Process.respond_to?(:fork)]
