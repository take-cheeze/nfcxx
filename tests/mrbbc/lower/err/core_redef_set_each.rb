# CORE_REDEF_LOWER: a Set's builtins would not run the program's each: refused, not lowered to something else.
class Set
  def each
    yield 9
    self
  end
end
Set.new([1]).map { |x| x }
