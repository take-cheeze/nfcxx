# a string only reachable after an earlier one ran: the second is made from what the first defined, the third from the second
class Gen
  class_eval "def first = :one"
  if method_defined?(:first)
    class_eval "def second = first.to_s + '+two'"
    class_eval "def third = second + '+three'" if method_defined?(:second)
  end
end
puts Gen.new.third
