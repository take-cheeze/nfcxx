# PARAM_FACTS: self is a plain object for a class of the program's own up to Object, and not for a core class's descendant
class Oops < StandardError
  attr_reader :code
  def initialize(code)
    @code = code
    super("oops")
  end

  def twice = @code * 2
end

class Words < Array
  def initialize(n)
    super()
    @n = n
  end

  def n = @n
end
Pt = Struct.new(:x) do
  def tag = @tag ||= x + 1
end
begin
  raise Oops.new(4)
rescue Oops => e
  p e.twice, e.code, e.message
end
w = Words.new(3)
w << 1
[w.n, w.size, Pt.new(5).tag]
