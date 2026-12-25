# super of initialize_copy and replace in a subclass of String
class Safe < String
  def initialize(_s = "") = super
  def initialize_copy(other)
    super
    @u = true
  end
  def u = @u
end
a = Safe.new("abc")
b = a.dup
p b, b.class, b.u, a.u
b << "d"
p a, b, a.clone.u
