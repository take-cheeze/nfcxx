# DYN_SEND_CACHE: a send of a name known at run time keeps its answer by the receiver's class, the name and the call. The
# program changes the answer between calls: the method is defined again, made private, undefined, taken by a singleton
# method and by an extended module, and the count of arguments changes.
class Cpu
  TABLE = [[:op, :lda, 1], [:op, :sta, 2], [:nop]]
  def op(name, n) = "#{name}/#{n}"
  def nop = :nop
  def run(i) = send(*TABLE[i])
  def call(name, *args) = public_send(name, *args)
  def lda(x = 0) = x + 1
end
module Loud
  def nop = :LOUD
end
c = Cpu.new
d = Cpu.new
out = []
3.times { 3.times { |i| out << c.run(i) } }
p out
p c.call(:lda), c.call(:lda, 5), (c.call(:lda, 1, 2) rescue "arity"), (c.call(:none) rescue "no method")
class Cpu
  def nop = :again
end
p c.run(2), d.run(2)
def d.nop = :single
p c.run(2), d.run(2)
c.extend(Loud)
p c.run(2), d.run(2)
class Cpu
  private :lda
end
p((c.call(:lda) rescue "private"), c.send(:lda, 2), c.run(0))
class Cpu
  public :lda
  undef_method :nop
end
p c.call(:lda), c.run(2), d.run(2), (Cpu.new.run(2) rescue "undefined")
0
