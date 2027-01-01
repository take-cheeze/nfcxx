# Sites that see several classes take their answers from one table (SITE_ANSWERS): here the methods are the ones that are not a
# cell's fast kind (an accessor, a define_method body, an alias, one with keywords, a private one), the methods of core classes
# under a builtin's name and their aliases (blank? for empty?), and the same name with one argument and with two. Each list
# runs twice, so the second round is all hits, and a def, a singleton method and an include in between must change the answers.
module Named
  def label
    "named:#{name}"
  end
end

class Cat
  attr_accessor :name
  def initialize(name)
    @name = name
  end
  define_method(:kind) { "cat" }
  def speak(loud: false)
    loud ? "MEOW" : "meow"
  end
  def option(key, default = nil)
    [:cat, key, default]
  end
  alias_method :title, :name
  def secret_of(other)
    other.secret
  end

  private

  def secret
    "c-#{@name}"
  end
end

class Dog
  attr_accessor :name
  def initialize(name)
    @name = name
  end
  define_method(:kind) { "dog" }
  def speak(loud: false)
    loud ? "WOOF" : "woof"
  end
  def option(key, default = nil)
    [:dog, key, default]
  end
  alias_method :title, :name
  def secret_of(other)
    other.secret
  end

  private

  def secret
    "d-#{@name}"
  end
end

class Array
  alias_method :blank?, :empty?
  def shift_all
    n = 0
    n += 1 while shift
    n
  end
end

class Hash
  alias_method :blank?, :empty?
  alias_method :fetch_it, :[]
end

class String
  alias_method :blank?, :empty?
  alias_method :plain_size, :size
  def size
    plain_size + 100
  end
end

def names(list)
  list.map { |o| o.name }
end

def kinds(list)
  list.map { |o| o.kind }
end

def loud(list)
  list.map { |o| o.speak(loud: true) + o.speak }
end

def titles(list)
  list.map { |o| o.title }
end

def options(list)
  list.map { |o| o.option(:a) } + list.map { |o| o.option(:a, 1) }
end

def blanks(list)
  list.map { |o| o.blank? }
end

def sizes(list)
  list.map { |o| o.size }
end

def secrets(a, b)
  out = []
  [a, b].each do |o|
    begin
      out << o.secret_of(o)
      out << o.secret_of(a)
    rescue NoMethodError
      out << :private
    end
  end
  out
end

def is_named(list)
  list.map { |o| o.is_a?(Named) }
end

pets = [Cat.new("a"), Dog.new("b"), Cat.new("c"), Dog.new("d")]
out = []
2.times do
  out << names(pets) << kinds(pets) << loud(pets) << titles(pets) << options(pets)
  out << blanks([[], {}, "", [1], { 1 => 2 }, "x"])
  out << sizes(["ab", [1, 2, 3], { 1 => 2 }, "c"])
  out << secrets(pets[0], pets[1])
  out << [[1, 2, 3].shift_all, { 1 => :one }.fetch_it(1)]
  out << is_named(pets)
end

# the answers change: a method defined again, one object's own method, a module included in one class
class Dog
  def name
    "dog!"
  end
  def kind
    "hound"
  end
end
own = pets[2]
def own.kind
  "own cat"
end
class Cat
  include Named
end
class Array
  def blank?
    :array
  end
end
2.times do
  out << names(pets) << kinds(pets) << titles(pets)
  out << blanks([[], {}, "", [1]])
  out << is_named(pets) << pets[0].label
end
out
