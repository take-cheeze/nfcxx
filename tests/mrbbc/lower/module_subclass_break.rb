# The assumptions a Module subclass breaks: a method of `class Foo < Module` runs with a module value as self, not an instance
# with Foo's ivar layout, so no static send, receiver fact or slot may take it for one. A name that both a module class and an
# ordinary class define, a self call between the module class's methods, a subclass of the module class that calls super, an
# ivar the module and an ordinary object share the name of, and a module value that is a constant (CRuby's run).
class Loud < Module
  def initialize(word)
    @word = word
    @count = 0
    define_method(:word) { word }
  end

  def shout = "#{shout_word}!"
  def shout_word = @word.to_s.upcase
  def bump = @count += 1
  def count = @count
end

class LoudPlus < Loud
  def initialize(word, extra)
    super(word)
    @extra = extra
  end

  def shout = super + "?" + @extra.to_s
end

class Sheep
  def initialize = (@word = :baa; @count = 10)
  def shout = "sheep #{@word}"
  def shout_word = @word
  def bump = @count += 1
  def count = @count
  def word = :wool
end

Plain = Loud.new(:plain)
class Mixed
  include Plain
  include LoudPlus.new(:plus, 2)
end
sheep = Sheep.new
loud = Loud.new(:hey)
things = [sheep, loud, LoudPlus.new(:yo, 7), Plain]
r = things.map { |t| t.shout }
r << things.map { |t| t.bump }.sum << things.map { |t| t.bump }.sum
r << things.map { |t| t.count } << things.map { |t| t.class }
r << Mixed.new.word << sheep.shout_word << loud.shout_word << Mixed.ancestors.size
r << loud.is_a?(LoudPlus) << LoudPlus.new(:a, 1).is_a?(Loud)
r
