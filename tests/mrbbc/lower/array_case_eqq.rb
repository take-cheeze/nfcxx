# Array#=== is ==, and `when *list` tests each element with its own ===.
class Even
  def ===(o) = o.is_a?(Integer) && o.even?
end
class Loud < StandardError; end
class Soft < StandardError; end

def lit(x)
  case x
  when [1, 2] then :pair
  when [] then :empty
  else :none
  end
end

def list(x, l)
  case x
  when 3, *l then :hit
  else :miss
  end
end

def errs(e, l)
  raise e, "m"
rescue *l => x
  x.class
end

x = [:a, 1]
l = [Integer, [1, 2], "z", Even.new]
[lit([1, 2]), lit(1), lit([]), lit([[1, 2]]), list(5, l), list([1, 2], l), list("z", l), list("y", l), list([1], l), list(3, []),
 list(4, [Even.new]), list(5, [Even.new]), errs(Loud, [Soft, Loud]), (errs(Loud, [Soft]) rescue :passed),
 x === [:a, 1], x === :a, [[:a, 1]].any?([:a, 1]), [[:a, 1]].grep([:a, 1]), {a: 1}.grep([:a, 1]), {a: 1}.any?([:a, 1]),
 {a: 1} === {a: 1}, [[1]].one?([1]), {a: 1}.one?([:a, 1]), [1].all?([1]), (1..3).any?(2)]
