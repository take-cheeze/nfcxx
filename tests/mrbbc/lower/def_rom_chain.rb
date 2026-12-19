# DEF_ROM: def tables whose runs are static nodes linked in place (mrbbc_def_rom), and the lists that change after
class A
  attr_reader :x
  def initialize = @x = 1
  def a = 1
  def b = 2
  private
  def hidden = 3
  public
  def c = hidden + 4
  def self.s1 = 10
  class << self
    def s2 = 20
  end
end

class A
  def d = 5
  def a = 11  # a redefinition in a reopened body
  private :b  # a row of a static run made private
end

class B < A
  def e = 6
  def f = 7
  def g = 8
end

class B
  alias h e
  def self.t1 = 1
  def self.t2 = 2
end
B.singleton_class.remove_method(:t1)

# a later `public :name` of the body: the row takes the visibility in its run (def_rom_fold)
class V
  def pub = priv1 + priv2
  private
  def priv1 = 1
  def priv2 = 2
  def made_public = 3
  X = 1
  attr_reader :y
  public :made_public
  def priv3 = 4
  protected :priv3
end

module M
  module_function
  def mf = 30
end

def top_level = 40

r = []
a = A.new
r << a.a << a.c << a.d << a.x << A.s1 << A.s2
r << (begin; a.b; rescue NoMethodError; :private_b; end)
r << (begin; a.hidden; rescue NoMethodError; :private_hidden; end)
r << A.instance_methods(false).sort
r << A.private_instance_methods(false).sort
bb = B.new
r << bb.e << bb.h << B.respond_to?(:t1) << B.t2 << B.instance_methods(false).sort
v = V.new
r << v.pub << v.made_public << (begin; v.priv1; rescue NoMethodError; :private_priv1; end)
r << V.public_instance_methods(false).sort << V.private_instance_methods(false).sort
r << M.mf << top_level
r
