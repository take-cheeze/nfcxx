# operators that a program defines on Time, String, Array, Hash and Range (Active Support's Time#+ of a Duration)
# allow-core-redef
class Dur; end
class Time
  def plus_with_duration(other)
    Dur === other ? 5 : plus_without_duration(other)
  end
  alias_method :plus_without_duration, :+
  alias_method :+, :plus_with_duration
end
class String
  def plus_with(other) = Dur === other ? 6 : plus_without(other)
  alias_method :plus_without, :+
  alias_method :+, :plus_with
end
p "a" + Dur.new
p Time.at(3) + Dur.new
class Array
  alias_method :plus_plain, :+
  def +(o) = o.nil? ? self : plus_plain(o)
end
class Hash
  def -(o) = reject { |k, _| k == o }
end
class Range
  alias_method :eqq_plain, :===
  def ===(o) = o.is_a?(Range) ? :range : eqq_plain(o)
end
x = [1]
p x + nil, x + [2], ({ a: 1, b: 2 } - :a), (1..3) === (1..2), (1..3) === 2
case 1..2 when 1..9 then p :in end
