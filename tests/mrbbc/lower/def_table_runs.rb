# Runs of defs, defined by one table call each: a class body's (public, private, protected, module_function), a
# `class << self` body's, a Class.new block's and the top level's, with every parameter form, a redefinition in a
# run, a run broken by a conditional def, `def self.name` runs and accessor lists.
def top_a(x) = x + 1
def top_b(x, y = 2) = x * y
def top_c(*r) = r.size

class DefRunA
  def initialize(v)
    @v = v
  end
  def plain = @v
  def one(a) = a + @v
  def opt(a, b = 10) = a + b
  def rest(a, *r) = [a, r]
  def kw(a, k: 3) = a + k
  def post(a, *r, z) = [a, r, z]
  def plain = @v * 2
  def +(o) = @v + o
  attr_reader :v
  attr_accessor :w1, :w2
  attr_writer :w3, :w4
  def w34 = [@w3, @w4]
  def self.c1 = :c1
  def self.c2(x) = [:c2, x]
  def self.c3(*r) = r
  def after_attr = :after
  private
  def hid1 = 1
  def hid2 = 2
  def hid3(x) = x
  protected
  def prot1(o) = o.hid_sum
  def prot2 = 2
  public
  def hid_sum = hid1 + hid2 + hid3(3)
  def peer(o) = prot2 + prot1(o)
  if 1 > 0
    def cond_a = :yes
  else
    def cond_a = :no
  end
  def cond_b = cond_a
  class << self
    def s1 = :s1
    def s2(x) = [:s2, x]
    private
    def s3 = :s3
    def s4 = :s4
    public
    def s34 = [s3, s4]
    attr_accessor :sa, :sb
  end
end

module DefRunM
  module_function
  def mf1 = :mf1
  def mf2(x) = [:mf2, x]
end

DefRunK = Class.new do
  def k1 = :k1
  def k2(x) = x * 3
end

o = DefRunA.new(5)
o.w1 = 1
o.w2 = 2
o.w3 = 3
o.w4 = 4
DefRunA.sa = :sa
DefRunA.sb = :sb
priv = [:hid1, :hid2, :hid3].map { |m| o.respond_to?(m) }
err = begin
  o.prot2
rescue NoMethodError
  :protected
end
res = [top_a(1), top_b(3), top_b(3, 4), top_c(1, 2, 3), o.plain, o.one(1), o.opt(1), o.opt(1, 2), o.rest(1, 2, 3), o.kw(1),
 o.kw(1, k: 9), o.post(1, 2, 3, 4), o + 1, o.v, o.after_attr, priv, err, o.hid_sum, o.peer(DefRunA.new(1)), o.cond_b,
 DefRunA.s1, DefRunA.s2(4), DefRunA.s34, DefRunM.mf1, DefRunM.mf2(2),
 DefRunK.new.k1, DefRunK.new.k2(2), o.w1, o.w2, o.w34, DefRunA.c1, DefRunA.c2(1), DefRunA.c3(1, 2), DefRunA.sa, DefRunA.sb]
res
