class Foo
  def empty?
    true
  end
end
class String
  def blank2?
    empty? || strip.empty?
  end
  def sz
    size + length
  end
end
class Array
  def blank2?
    empty?
  end
end
class Symbol
  alias_method :blank2?, :empty?
end
[Foo.new.empty?, "".blank2?, " ".blank2?, "a".blank2?, [].blank2?, [1].blank2?, "ab".sz, :a.blank2?, :"".blank2?]
