# super and alias_method of the core methods of Hash, in a subclass
def t(n) = begin; p [n, yield]; rescue Exception => e; p [n, e.class, e.message]; end
class H < Hash
  alias_method :rs, :store
  alias_method :ra, :assoc
  def ck(k) = k.to_s
  def []=(k, v)
    super(ck(k), v)
  end
  def store(k, v) = super(ck(k), v)
  def assoc(k) = super(ck(k))
  def key?(k) = super(ck(k))
end
h = H.new
t(1) { h.rs(:x, 1); h }
t(2) { h.store(:x, 1); h }
t(3) { h[:y] = 1; h }
t(4) { [h.ra(:x), h.ra("x"), h.ra(:y), h.assoc(:y)] }
t(6) { Hash.new.tap { |x| x[1] = 2 } }
t(7) { Hash.new }
a = [1, 2]
t(8) { Hash[*a] }
