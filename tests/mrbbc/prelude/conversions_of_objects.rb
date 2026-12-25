# Integer(), Float() and Array() of a program's object ask it for the conversion (redis's Integer(expires_in) of an ActiveSupport::Duration)
class Span
  def initialize(n) = @n = n
  def to_i = @n
  def to_f = @n.to_f
  def to_a = [@n]
end
class Whole
  def to_int = 7
  def to_i = 8
  def to_ary = nil
  def to_a = [9]
end
class Wrong
  def to_i = "x"
  def to_f = nil
  def to_a = 3
end
class Failing
  def to_i = raise(ArgumentError, "no")
end
p Integer(Span.new(3)), Float(Span.new(3)), Array(Span.new(3)), Integer(Whole.new), Array(Whole.new), Array(Object).size
p Integer(Span.new(2**70)), Integer(Object.new, exception: false), Float(Wrong.new, exception: false)
[-> { Integer(Wrong.new) }, -> { Float(Wrong.new) }, -> { Array(Wrong.new) }, -> { Integer(Failing.new) }, -> { Integer(Object) }].each do |f|
  f.call
rescue ArgumentError, TypeError => e
  puts "#{e.class}: #{e.message}"
end
require "rbconfig"
p RbConfig::CONFIG["rubylibdir"].class
