# A Proc in a `when` (or grep's pattern) is called with the value; Comparable is a String's, a Symbol's and a number's module
big = ->(x) { x.is_a?(Integer) && x > 5 }
kinds = [7, 2, "b", :c, 1.5, nil, [1]].map do |value|
  case value
  when big then :big
  when Comparable then :comparable
  else :other
  end
end
class Picky
  def ===(other) = other == 2
end
picked = [1, 2, 3].map { |x| case x when Picky.new then :picked else :no end }
[kinds, picked, [1, 7, 9].grep(big), [1, 7].grep_v(big), big === 9]
