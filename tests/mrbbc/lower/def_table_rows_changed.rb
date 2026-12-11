# Rows of def table runs that change after the run: an alias of one (and onto one), visibility set after the def, a
# redefinition by a later run, private_class_method and module_function of a row, instance_methods, remove_method of a
# singleton row, super from and into rows, and a Method of a row (CRuby's run: the pinned mruby has no mruby-metaprog
# or mruby-method).
class RowBase
  def a = :base_a
  def b = :base_b
  def c(x) = [:base_c, x]
end

class RowA < RowBase
  def a = super.to_s + "a"
  def b = :b1
  def c(x) = [:c, super(x)]
  def d = :d
  def e = :e
  def f = :f
  alias b_old b
  alias e f
  private :d
  def b = [:b2, b_old]
  def g = d
  def h = :h
  def i = :i
  def self.s1 = :s1
  def self.s2 = :s2
  def self.s3 = :s3
  private_class_method :s2
  def self.s4 = s2
end

class RowA
  def h = :h2
  def j = :j
end

module RowM
  def m1 = :m1
  def m2 = :m2
  def m3 = :m3
  module_function :m2
end

# a later table redefines names an earlier one defined (and one the same body defines twice): one method per name, so
# remove_method leaves none behind
class RowC
  def x = :x1
  def y = :y1
  def self.t1 = :t1
  def self.t2 = :t2
end

class RowC
  def y = :y2
  def z = :z1
  def w = :w1
  def w = :w2
  def self.t1 = :t1b
  def self.t3 = :t3
  define_method(:x) { :x2 }
end

c = RowC.new
t = [RowC.t1, RowC.t2, RowC.t3]
RowC.singleton_class.remove_method(:t1)
rowc = [c.x, c.y, c.z, c.w, t, RowC.respond_to?(:t1), RowC.t2, RowC.instance_methods(false).sort]

o = RowA.new
s2 = begin
  RowA.s2
rescue NoMethodError
  :private
end
d = begin
  o.d
rescue NoMethodError
  :private
end
m = o.method(:c)
s3 = RowA.s3
RowA.singleton_class.remove_method(:s3)
res = [o.a, o.b, o.b_old, o.c(1), d, o.e, o.f, o.g, o.h, o.i, o.j, RowA.s1, s2, s3, RowA.respond_to?(:s3), RowA.s4, RowM.m2,
 RowA.instance_methods(false).sort, RowA.private_instance_methods(false), o.respond_to?(:d), o.respond_to?(:e), m.call(2), rowc]
res
