# Marshal.load fills an instance of a String's, an Array's or a Hash's subclass without calling the subclass's own methods.
class Buf < String
  def initialize(_str = "") = super
  def replace(v) = super(v.gsub("<", "&lt;"))
  def <<(v) = super(v.gsub("<", "&lt;"))
  def concat(v) = super(v.gsub("<", "&lt;"))
  def initialize_copy(o) = (super; @copied = true)
end
class Doubled < Array
  def <<(v) = super(v * 2)
  def push(*v) = super(*v, *v)
end
class Named < Hash
  def []=(k, v)
    super(k.to_s, v)
  end
  def store(k, v) = super(k.to_s, v)
end
b = Marshal.load(Marshal.dump(Buf.new("<a>é")))
p b.bytes, b.class, b.encoding, b.instance_variables
d = Doubled.new([1, 2])
p Marshal.load(Marshal.dump(d)), Marshal.load(Marshal.dump(d)).class
h = Named.new
h[:a] = 1
h.merge!({ b: 2 })
r = Marshal.load(Marshal.dump(h))
p r, r.class
r[:c] = 3
p r
p Marshal.load(Marshal.dump([[1, "x"], { a: [2] }]))
