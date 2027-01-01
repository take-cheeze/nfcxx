# The answers that call sites keep for one another, by the receiver's class, the name and the count of arguments: sites that see
# allow-core-redef
# many classes, asked again after the program defines, redefines, includes, extends, hides or removes what they answered with.
class Integer
  def tagged = "int #{self}"
end
class String
  def tagged = "str #{self}"
end
class Array
  def tagged = "ary #{size}"
end
class Hash
  def tagged = "hash #{size}"
end
class NilClass
  def tagged = "nil"
end
module Tagging
  def tagged = "mod #{self.class}"
end
class A
  def tagged = "a"
  def twice(x, y = x) = [x, y]
end
class B < A
  def tagged = "b>" + super
end
class C
  include Tagging
end
class D
  def method_missing(name, *args) = "missing #{name} #{args.size}"
  def respond_to_missing?(*) = true
end
class E
  def self.tagged = "class E"
end
class Text < String
  def tagged = "text>" + super
end

def ask(v)
  v.tagged
rescue NoMethodError => e
  "none: #{e.name}"
end
def ask_too(v)
  v.tagged
rescue NoMethodError => e
  "none too: #{e.name}"
end
def ask_all(list) = list.map { |v| [ask(v), ask_too(v)].uniq.join("|") }

text = Text.new("t")
values = [1, "s", [1], { a: 1 }, nil, A.new, B.new, C.new, D.new, E, A, 2.5, :sym, text, 1..2, true]
2.times { puts ask_all(values).inspect }

# a method that the program gives a core class only now
class Float
  def tagged = "flt"
end
class Symbol
  def tagged = "sym"
end
puts ask_all(values).inspect

# redefined, and an ancestor changed
class Integer
  def tagged = "int again #{self}"
end
class A
  def tagged = "a again"
end
module Tagging
  def tagged = "mod again"
end
puts ask_all(values).inspect

# a singleton method and an extend of one object among others of its class
one, other = A.new, A.new
puts ask_all([one, other]).inspect
def one.tagged = "only one"
puts ask_all([one, other, one]).inspect
other.extend(Tagging)
puts ask_all([one, other, A.new]).inspect

# include and prepend after the answers
class A
  prepend Tagging
end
puts ask_all(values).inspect
module Kernel
  def late_name = "kernel late"
end
def late(v)
  v.late_name
rescue NoMethodError
  "no"
end
p [1, "s", A.new, E].map { |v| late(v) }

# one name, several counts of arguments, and a count the method refuses
def count_one(o) = o.twice(1)
def count_two(o) = o.twice(1, 2)
def count_none(o)
  o.twice
rescue ArgumentError => e
  e.message
end
2.times { p [A.new, B.new].map { |o| [count_one(o), count_two(o), count_none(o)] } }

# a public method made private: a call with a receiver no longer reaches it, one without does
class C
  def shown = "shown"
  def inside = shown
end
class A
  def shown = "a shown"
end
def show(v)
  v.shown
rescue NoMethodError => e
  e.message[/\Aprivate method|\Aundefined method/]
end
2.times { p [C.new, A.new].map { |v| show(v) } + [C.new.inside] }
class C
  private :shown
end
2.times { p [C.new, A.new].map { |v| show(v) } + [C.new.inside] }

# a protected one: the answer goes by the caller
class P
  def initialize(n) = @n = n
  def same?(o) = n == o.n
  protected
  attr_reader :n
end
def outside(v)
  v.n
rescue NoMethodError
  "protected"
end
2.times { p [P.new(1).same?(P.new(1)), P.new(1).same?(P.new(2)), outside(P.new(1))] }

# removed and undefined
class String
  remove_method :tagged
end
class B
  undef_method :tagged
end
puts ask_all(["s", B.new, text, A.new]).inspect rescue p $!.class

# many classes that come and go, one site for all
made = (1..60).map do |i|
  c = Class.new { define_method(:tagged) { "made #{i}" } }
  Array.new(200) { |k| "g#{k}" }
  ask(c.new)
end
p made.uniq.size, made.last

# respond_to? of values of core and program classes
p [1, "s", [], {}, nil, A.new, C.new, D.new, E].map { |v| [v.respond_to?(:each), v.respond_to?(:tagged), v.respond_to?(:upcase), v.respond_to?(:shown)] }

# a subclass of a core class with modules: a builtin's name defined below the core class, on it, above it, or in a module of either
module Sized
  def sized = "sized #{size}"
end
class Bag < Hash
  include Sized
end
class Row < Array
  include Sized
  def last = "row's last"
end
def peek(v) = [v.size, v.sized, v.first, v.key?(:a)]
def ends(v) = [v.first, v.last, v.sized]
bag = Bag.new.merge!(a: 1)
row = Row.new([1, 2])
2.times { p peek(bag), ends(row) }
module Sized
  def first = "module's first"
end
p peek(bag), ends(row)
class Bag
  def size = 99
  def key?(k) = "bag's #{k}"
end
class Array
  def last = "array's last"
end
p peek(bag), ends(row), [3, 4].last
class Row
  remove_method :last
end
p ends(row)

# a builtin's name, redefined on a core class or a subclass of one over an alias of the builtin, at sites that have asked before
class Hash
  alias plain_reject reject
  def reject(&b) = [:hash, plain_reject(&b).to_a]
end
class Bag
  alias plain_select select
  def select(&b) = [:bag, plain_select(&b).to_a]
end
class String
  alias plain_upcase upcase
  def upcase = "<#{plain_upcase}>"
end
class Array
  alias plain_first first
  def first(*a) = [:first, plain_first(*a)]
end
def redone(v) = [v.reject { |k, _| k == :a }, v.select { |k, _| k == :a }]
def loud(v) = v.upcase
3.times do
  p redone({ a: 1, b: 2 }), redone(Bag.new.merge!(a: 1, b: 2))
  p loud("ab"), loud(Text.new("cd")), loud("ab"), [5, 6].first, [5, 6].first(1)
end

# the builtin aliased in a subclass that then overrides it, by the alias and by super
class Keyed < Hash
  alias_method :plain_set, :[]=
  alias_method :plain_update, :update
  alias_method :plain_key?, :key?
  alias_method :plain_get, :[]
  def []=(k, v)
    plain_set(k.to_s, v)
  end
  def update(o) = o.each { |k, v| self[k] = v } && self
  alias_method :merge!, :update
  def key?(k) = super(k.to_s)
  alias_method :include?, :key?
  def [](k) = super(k.to_s)
end
3.times do
  k = Keyed.new
  k[:a] = 1
  k.update(b: 2).merge!(c: 3)
  k.plain_update("d" => 4)
  p k, [k[:a], k.plain_get("b"), k.plain_get(:b)], [k.key?(:c), k.include?(:d), k.plain_key?(:c), k.plain_key?("c")]
end
