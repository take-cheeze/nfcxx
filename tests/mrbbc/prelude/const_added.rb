# Module#const_added: after a class or a module is made (not when it is opened again), after an assignment, const_set and autoload
SEEN = []
module Watch
  def const_added(name)
    SEEN << [self.to_s, name]
    super
  end
end
class Module
  prepend Watch
end

module Space
  SEEN << :body
  LIMIT = 3
  class Room
    SEEN << Space.const_defined?(:Room)
    NAME = "room"
  end
  class Room; end
  ANON = Class.new
end
module Space; end
Space::LATER = [1, 2]
Space.const_set(:SET, :v)
Space.send(:const_set, "SENT", 1)
TOP = 1.5
p SEEN
p Space::ANON.name, Space::LIMIT, Space::LATER, Space::SENT

# a class's own hook, and its order after inherited
SEEN.clear
class Base
  def self.inherited(sub)
    super
    SEEN << [:inherited, sub.name]
  end
  def self.const_added(name)
    SEEN << [:own, name, const_get(name).class]
    super
  end
  class Child < Base
    X = 1
  end
end
class Sub < Base; end
p SEEN

# a hook that raises: the constant is there
class Strict
  def self.const_added(name)
    raise ArgumentError, "no #{name}" if name.start_with?('BAD')
  end
  begin
    BAD = 1
  rescue ArgumentError => e
    puts e.message
  end
  p BAD
end
begin
  Strict.const_set(:BAD2, 2)
rescue ArgumentError => e
  puts e.message
end

# methods a module gives to a program's subclass of a core class, under names that the core class has
module Counted
  def count(all = false) = [:count, all]
  def sum = [:sum, size]
  def tally(by = 1) = by
end
class Words < String
  include Counted
end
class Row < Array
  include Counted
end
class Table < Hash
  include Counted
  def count(...) = super
end
p Words.new("ab").count, Words.new("ab").count(true), Words.new("ab").sum, Words.new("ab").tally, "hello".count("l")
p Row.new([1]).count, Row.new([1]).sum, Row.new.tally(2), [1, 2].sum, [1, 2].count
p Table.new.count, Table.new.sum, { a: 1 }.count
p nil.to_f, [nil, 2].map(&:to_f)
