# Class.new and Class.new(superclass) with a literal block: the block runs with the new class as self and as its argument
# (CRuby's class_eval of it), so a def in it is a method of the class, `def self.m` a class method, define_method, attr_* and
# instance variables are the class's; a bare private, protected or public sets the block's default visibility (CRuby's; the
# pinned mruby ignores it in a block); super in its methods starts at the superclass; a break in it is the call's value.
class Base
  def hi = "hi"
  def size = 1
end
Klass = Class.new(Base) do |k|
  def greet = [hi, self.class == Klass]
  def size = super + 10
  private
  def secret = 1
  public
  def reveal = secret + 1
  protected
  def guarded = 2
  public
  def self.make = new
  attr_accessor :value
  define_method(:dm) { :dm }
  @arg = k
  def self.arg = @arg
end
local = Class.new { def x = 5 }
sub = Class.new(local) { def x = super * 2 }
broken = Class.new { break 42 }
v = Klass.new
v.value = 7
r = [v.greet, v.size, v.reveal, (v.secret rescue $!.class), (v.guarded rescue $!.class), Klass.make.class == Klass, v.dm]
r << (Klass.arg == Klass) << v.value << local.new.x << sub.new.x << broken << Klass.superclass
r
