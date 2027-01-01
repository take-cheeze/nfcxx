# --compact: `new` is mrbbc_new_kind and mrbbc_alloc, which remember a class whose instances are plain objects. The classes
# that are not (a subclass of Array, Hash or String, a Struct, an exception, a class made at run time) keep their own, and
# a class reopened between two rounds (a new initialize, an included module, more variables) is still read as it is then.
class Plain
  attr_reader :a, :b
  def initialize(a, b)
    @a = a
    @b = b
  end
end
class Child < Plain
  def initialize(a)
    super(a, a * 2)
    @c = a + 1
  end
  def c = @c
end
class Bare; end
class List < Array; end
class Table < Hash; end
class Text < String; end
class Oops < StandardError; end
Pair = Struct.new(:l, :r)
module Tagged
  def tag = "t#{@a}"
end
def round(k)
  out = []
  3.times do |i|
    out << Plain.new(i, k).a + Plain.new(i, k).b
    out << Child.new(i).c
    out << Bare.new.class.name
    out << (List.new << i << k).size
    t = Table.new
    t[i] = k
    out << t.size
    out << Text.new("ab").size
    out << Oops.new("m#{i}").message
    out << Pair.new(i, k).r
    out << Class.new.new.class.class.name
    out << [Array.new(2, i), Hash.new(k)[0]]
  end
  out
end
first = round(1)
class Plain
  include Tagged
  def initialize(a, b)
    @b = a
    @a = b
    @extra = [a, b]
  end
  def extra = @extra
end
class Bare
  def initialize
    @made = 1
  end
  def made = @made
end
second = round(2)
[first, second, Plain.new(5, 6).tag, Plain.new(5, 6).extra, Bare.new.made, (Tagged.new rescue "no new")]
