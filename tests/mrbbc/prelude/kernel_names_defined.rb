# frozen_string_literal: true

# Kernel#String, and the functions of Kernel and methods of Object as self calls when some class of the program has a method of the
# name: that class's objects run their own, every other self runs the builtin
class Other
  def Array(*) = [:other, :Array]
  def Integer(*) = [:other, :Integer]
  def Float(*) = [:other, :Float]
  def Hash(*) = [:other, :Hash]
  def String(*) = [:other, :String]
  def Rational(*) = [:other, :Rational]
  def Complex(*) = [:other, :Complex]
  def rand(*) = [:other, :rand]
  def srand(*) = [:other, :srand]
  def sleep(*) = [:other, :sleep]
  def catch(*) = [:other, :catch]
  def throw(*) = [:other, :throw]
  def loop = [:other, :loop, yield]
  def putc(*) = [:other, :putc]
  def tap = [:other, :tap, yield]
  def then = [:other, :then, yield]
  def itself = [:other, :itself]
  def instance_variable_get(*) = [:other, :ivar]
  def block_given? = [:other, :bg]
  def at_exit = [:other, :at_exit, yield]
  def trap(*) = [:other, :trap]
end
module Calls
  def run(&blk)
    p Array(nil), Integer("12"), Float("1.5"), Hash(nil), String(3), Rational(1, 2), Complex(1, 2)
    p rand(1), srand(3).class, sleep(0)
    p(catch(:x) { throw :x, 3 })
    n = 0
    p(loop { n += 1; break n if n > 2 })
    p putc("x").class, tap { 1 }.class, self.then { 3 }, itself.class, instance_variable_get(:@a), block_given?
    p trap("USR1", "DEFAULT").class
  end
end
class Me
  include Calls
  extend Calls
end
class Sub < Other
  def run = p(Array(1), Integer(1), String(1), rand(9), loop { 5 }, tap { 6 }, instance_variable_get(:@a), at_exit { 7 })
end
Me.new.run
Me.run {}
Sub.new.run
class BadStr
  def to_s = 3
  undef_method :to_str if method_defined?(:to_str)
end
[BadStr.new].each do |v|
  String(v)
rescue TypeError, NoMethodError => e
  p e.class
end
p String(nil), String(:a), String("s")
