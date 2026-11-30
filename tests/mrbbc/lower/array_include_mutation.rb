class GrowingMember
  def initialize(array)
    @array = array
  end
  def ==(other)
    @array << "added"
    false
  end
end
class IncludeEscape
  def visit
    yield
  end
  def ==(other)
    visit { return true }
    false
  end
end
def escaped_include
  [IncludeEscape.new].include?(0)
end
array = []
array << GrowingMember.new(array)
[array.include?("added"), array.size, escaped_include]
