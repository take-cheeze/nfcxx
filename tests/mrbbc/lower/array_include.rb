class Member
  def initialize(value)
    @value = value
  end
  def ==(other)
    @value == other
  end
end
class OverridesInclude
  def include?(value)
    value + 2
  end
end
result = [ [1, 2].include?(2), [1, 2].include?(3), [].include?(nil), [nil, false].include?(false),
  ["x", "y"].include?("y"), [[1, 2]].include?([1, 2]), [Member.new(7)].include?(7),
  [Member.new(7)].include?(8), OverridesInclude.new.include?(40), "abc".include?("b") ]
result
