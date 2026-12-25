# frozen_string_literal: true

# The hooks a definition runs
class Root
  LOG = []
  def self.inherited(sub)
    super
    LOG << [:inherited, sub.name, sub.superclass.name, sub.instance_methods(false)]
  end

  def self.method_added(name)
    LOG << [:added, self.name, name]
    super
  end

  def self.singleton_method_added(name) = (LOG << [:sadded, self.name, name] unless name == :singleton_method_added)
  def first = 1
end
class Kid < Root
  def second = 2
  def self.third = 3
  attr_reader :fourth
  alias fifth second
  define_method(:sixth) { 6 }
end
class Kid
  def seventh = 7
end
class Grand < Kid; end
module Holder
  class Inner < Root; end
end
c = Class.new(Root) { def eighth = 8 }
p c.name
Root::LOG.each { |l| p l }
class Plain
  class << self
    attr_accessor :kids
    def inherited(k) = (self.kids ||= []) << k.name
  end
end
class A1 < Plain; p superclass.kids; end
class A2 < Plain; end
p Plain.kids, A1.kids
class A3 < A1; end
p A1.kids
begin
  class Bad
    def self.inherited(k) = raise("no kids: #{k.name}")
  end
  class Worse < Bad
    p :never
  end
rescue => e
  p e.message
end
# prepended, prepend_features and method_added that redefines
module Loud
  def self.prepended(base) = (puts "prepended to #{base}")
  def hi = "#{super}!"
end
module Quiet
  def self.prepend_features(base)
    puts "features of #{base}"
    super
  end
  def hi = super.downcase
end
class Greeter
  def hi = "HI"
  prepend Loud, Quiet
end
p Greeter.new.hi, Greeter.ancestors.first(3)
class Greeter2
  def self.hi = "HI"
  singleton_class.prepend(Loud)
end
p Greeter2.hi
class Wrapped
  def self.method_added(name)
    return if @busy || name == :skip
    @busy = true
    original = instance_method(name)
    define_method(name) { |*a| [:wrapped, original.bind_call(self, *a)] }
    @busy = false
  end
  def one = 1
  def skip = 0
  def two(x) = x * 2
end
w = Wrapped.new
p w.one, w.skip, w.two(4)
begin
  class Strict
    def self.method_added(name) = (raise ArgumentError, "no #{name}" if name == :bad)
    def good = 1
    def bad = 2
    p :unreached
  end
rescue ArgumentError => e
  p e.message
end
p Strict.new.good
class Model
  class << self
    attr_reader :made
    def inherited(k)
      super
      @made = k.new
    end
  end
  def initialize = @a = 1
end
class Sub < Model
  def initialize
    super
    @b = 2
  end
  def sum = @a + (@b || 0)
end
p Model.made.class, Model.made.sum, Sub.new.sum
o = Object.new
def o.singleton_method_added(n) = (puts "o has #{n}")
def o.x = 1
o.define_singleton_method(:y) { 2 }
[1].each do
  c = Class.new(Plain) { p superclass.kids.size }
end
def early
  Class.new(Bad)
rescue => e
  e.class
end
p early
