# Module.new with a literal block (CRuby's; the pinned mruby ignores a bare private or module_function in a block): the
# block runs with the new module as self (CRuby's module_eval of it), so its defs are the module's methods, a bare private
# or module_function sets the block's default visibility, attr_* and `def self.m` are the module's, and the module is named
# by the constant that holds it. A constant read in the block or its methods resolves lexically.
LEVEL = :top
Greeting = Module.new do
  def greet = "hi #{name}"
  def shout = greet.upcase
  private
  def hidden = :h
  public
  def reveal = hidden
  attr_accessor :mood
  def self.kind = :greeting
  def level = LEVEL
end
Util = Module.new do
  module_function
  def twice(x) = x * 2
end
class Person
  include Greeting
  def name = "bob"
end
class Base
  def hello = :base
end
class Child < Base
  local = Module.new { def hello = super.then { |s| [:mod, s] } }
  include local
end
plain = Object.new
plain.extend(Module.new { def tag = :extended })
p1 = Person.new
p1.mood = :ok
r = [p1.greet, p1.shout, p1.reveal, (p1.hidden rescue $!.class), p1.mood, Greeting.kind, p1.level, Greeting.name]
r << Util.twice(4) << (Object.new.extend(Util).twice(1) rescue $!.class) << Child.new.hello << plain.tag
r << Person.include?(Greeting) << Greeting.class << Module.new.class
r
