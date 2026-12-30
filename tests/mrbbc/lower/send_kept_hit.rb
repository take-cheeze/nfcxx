# A send site's cell keeps a hit that is never fast (a run-time accessor, an alias, a define_method body); the same receiver
# and call take it again at the cell's entry (mrbbc_find_ic_self). What ends the kept answer: another receiver, another
# count, a redefinition, a visibility change, a singleton method, and an extended module.
class Conf
  NAMES = [:level, :mode]
  NAMES.each { |n| attr_accessor n }
  def initialize
    @level = 1
    @mode = :a
  end
  def lvl = level
  alias_method :rank, :lvl
  define_method(:twice) { |x = 2| level * x }
end

class User
  def initialize(c)
    @conf = c
  end
  def read = @conf.level
  def rank = @conf.rank
  def twice(*a) = @conf.twice(*a)
  def conf=(c)
    @conf = c
  end
end

a = Conf.new
b = Conf.new
b.level = 5
u = User.new(a)
out = []
4.times { out << u.read << u.rank << u.twice }
u.conf = b
3.times { out << u.read << u.rank << u.twice << u.twice(3) }
u.conf = a
a.level = 7
out << u.read << u.rank << u.twice
p out

# a singleton method on the kept receiver
def a.level = 100
p [u.read, u.rank, u.twice]
u.conf = b
p [u.read, u.rank, u.twice]

# a redefinition
class Conf
  def level = @level * 10
end
p [u.read, u.rank, u.twice]

# an extended module
module Loud
  def rank = :loud
end
b.extend(Loud)
p [u.read, u.rank]
c = Conf.new
u.conf = c
p [u.read, u.rank]

# a visibility change: the explicit receiver's call fails, self's does not
class Conf
  private :level
end
begin
  u.read
rescue NoMethodError => e
  p e.class
end
p [u.rank, u.twice]
