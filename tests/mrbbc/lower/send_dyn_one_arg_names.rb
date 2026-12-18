# send(name, arg) with a name known only at run time: the one-argument builtins (operators, reflection, String and Array builtins, accessors, push and <<, join, start_with?, key?, count, take, the predicates) answer from the runtime's table, and a program's own operator runs for its object.
def fwd(a, name, *args, &block) = a.send(name, *args, &block)
class P
  def +(o) = :plus_called
  def to_s = "P!"
end
r = [fwd([1, 2], :include?, 2), fwd("abc", :include?, "b"), fwd({ a: 1 }, :key?, :a), fwd([1, 2, 3], :fetch, 1), fwd([1, 2, 3], :take, 2),
     fwd([1, 2, 3], :drop, 1), fwd([1, 2], :push, 3), fwd([1, 2], :<<, 3), fwd([1, 2], :join, "-"), fwd("abc", :start_with?, "a"),
     fwd("abc", :end_with?, "bc"), fwd(1, :+, 2), fwd(5, :<, 6), fwd("a", :==, "a"), fwd([1, 2, 2], :count, 2), fwd([1, 2], :is_a?, Array),
     fwd([1], :respond_to?, :push), fwd([3, 4], :[], 1), fwd(P.new, :+, 1), fwd([1, 2, 3], :any?, Integer), fwd([[1], [2]], :delete, [1]),
     fwd(7, :<=>, 3), fwd("x", :equal?, "x"), fwd(2, :**, 3)]
r
