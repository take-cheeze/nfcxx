class String
  BLANK_RE = /\A[[:space:]]*\z/
  LIMIT = 3
  def blank3?
    BLANK_RE.match?(self)
  end
  def limit3
    LIMIT
  end
end
class Array
  FIRST = :f
  def first3
    FIRST
  end
end
[" ".blank3?, "a".blank3?, "x".limit3, [1].first3, String::LIMIT, Array::FIRST]
