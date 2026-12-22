# Forms gems of the Discourse boot use: several statements in an interpolation (string, symbol, regexp, heredoc), a non-ASCII method
# name, `break` of a general value, `retry` as a method body's value and `**nil`. The .want is CRuby's.
LOG = []
def side(x) = (LOG << x; x)
a = 1
parts = ["v=#{side(a); a + 1}.", "#{side(2); side(3)}" + :"s#{side(4); 5}".to_s, /x#{side(6); 7}y/.source]
text = <<~H
  line #{side(8); 9} end
H
class U
  def self.❨╯°□°❩╯︵┻━┻ = "flip"
end
def first_big(list)
  list.each do |x|
    break x > 1 ? x * 10 : -x if x > 0
  end
end
TRIES = [0]
def flaky
  TRIES[0] += 1
  raise "x" if TRIES[0] < 3
  "ok after #{TRIES[0]}"
rescue
  retry
end
def rest(*a, **nil) = a.size
result = [parts, text, U.send(:"❨╯°□°❩╯︵┻━┻").bytes.size, first_big([0, 3, 4]), first_big([0, 1]),
          [1, 2, 3].each { |x| break [x, x * 2] if x == 2 }, flaky, rest(1, 2), rest, LOG]
result
