# attr_reader, attr_writer and attr_accessor give the Array of the names they define, so `private attr_reader :a` makes
# the accessors private; private, protected and public take one Array of names. A class body that ends in an attr_* call
# has that Array as its value.
class AtvK
  def initialize; @a = 1; @b = 2; @c = 3; @d = 4; end
  private attr_reader :a
  private attr_accessor :b
  protected attr_writer :c
  attr_reader :d
  def go; [a, b, (self.b = 9), d]; end
end
class AtvV
  X = [attr_reader(:a, :b), attr_writer(:c, "d"), attr_accessor(:e, :f), send(:attr_accessor, :z)]
  n = "g"
  Y = [attr_reader(n), attr_accessor(n + "h")]
end
class AtvL
  def a; end
  def b; end
  def c; end
  def d; end
  private [:a, :b]
  protected [:c]
  public []
  private [:d]
  public [:d]
end
class AtvS
  class << self
    private attr_reader :conf
    def get; @conf = 3; conf; end
  end
end
v = class AtvB; attr_reader :a; end
w = class AtvC; attr_accessor :x, :y; end
c = Class.new { attr_writer :p }
m = Module.new do
  @r = attr_reader :q
  def self.r; @r; end
end
k = AtvK.new
l = AtvL.new
vis = [:a, :b, :b=, :c=, :d].map { |n| [k.respond_to?(n), k.respond_to?(n, true)] }
r = [vis, k.go, AtvK.private_instance_methods(false).sort, AtvV::X, AtvV::Y,
     AtvL.private_instance_methods(false).sort, AtvL.public_instance_methods(false).sort, l.respond_to?(:c), l.respond_to?(:c, true),
     AtvS.get, AtvS.respond_to?(:conf), v, w, m.r, c.instance_methods(false)]
r
