# frozen_string_literal: true

# warn's keywords, and caller and warn in a program that has a method of the name on some class
class Deep
  def caller = :mine
  def warn(*a, **k) = [:own, a, k]
  def go = [caller, warn("x", uplevel: 1), warn("q")]
end
class Other
  C = caller(0).size > 0
  def go = [caller.class, caller(0).class, caller_locations(0).class]
end
p Deep.new.go, Other.new.go, Other::C
p warn("gone", category: :deprecated), warn("nothing", category: :performance)
begin; warn("x", category: :zork); rescue ArgumentError => e; p e.message; end
begin; warn("x", uplevel: -1); rescue ArgumentError => e; p e.message; end
$stderr = $stdout
p warn("shown"), warn("shown", category: :experimental), warn("a", "b", uplevel: nil), warn(uplevel: 0)
begin; warn(a: 1); rescue ArgumentError => e; p e.message; end
