# reopening Regexp, Proc, Exception and Set (ActiveSupport's core_ext/object/json.rb and friends): the methods reach every instance
class Regexp
  def as_json(options = nil) = to_s
  def pat = source
end
class Proc
  def twice(x) = call(call(x))
end
class Exception
  def as_json(options = nil) = message
end
class Set
  def total = to_a.sum
end
[/a+/.as_json, /b/.pat, proc { |x| x + 1 }.twice(1), RuntimeError.new("boom").as_json, ArgumentError.new("bad").as_json, Set.new([1, 2]).total]
