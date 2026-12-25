# Kernel.raise, Kernel.format, ... in a class that defines a method of the name
class A
  def raise(*a) = "mine #{a.size}"
  def format(*a) = "fmt"
  def Integer(x) = "int"
  def sleep(*) = "zz"
  def t
    p raise, raise(1), format("%d", 1), Integer("3"), sleep(0)
    p Kernel.format("%03d", 7), ::Kernel.format("%x", 255), Kernel.Integer("12"), Kernel.sleep(0)
    begin; Kernel.raise(ArgumentError, "k"); rescue ArgumentError => e; p e.message; end
    args = [TypeError, "sp"]
    begin; ::Kernel.raise(*args); rescue TypeError => e; p e.message; end
    begin; ::Kernel.raise("s"); rescue => e; p e; end
    p Kernel.loop { break 5 }, Kernel.catch(:a) { Kernel.throw(:a, 6) }
  end
end
A.new.t
