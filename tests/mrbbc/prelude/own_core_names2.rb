# The core forms of closed_world_prelude.rb take some counts of arguments only: in a program with a method of each name, a core value's
# other calls still reach the builtin
class Every
  def gsub(*) = :own
  def sub(*) = :own
  def strip(*) = :own
  def match(*) = :own
  def match?(*) = :own
  def floor(*) = :own
  def ceil(*) = :own
  def round(*) = :own
  def truncate(*) = :own
  def step(*) = :own
  def upto(*) = :own
  def downto(*) = :own
  def div(*) = :own
  def size = :own
  def bit_length = :own
  def split(*) = :own
  def chars = :own
  def bytes = :own
  def count(*) = :own
  def [](*) = :own
  def %(other) = :own
  def **(other) = :own
  def rationalize(*) = :own
  def fnmatch?(*) = :own
  def included_modules = :own
  def attr_accessor(*) = :own
  def attr_reader(*) = :own
  def private_constant(*) = :own
end

own = Every.new
[own, "a-b-a"].each do |v|
  p v.gsub("a", "x"), v.sub("a", "y"), v.strip, v.split("-"), v.split("-", 2), v.chars, v.bytes, v.size, v.count("a")
  p v.match?(/b/), v.match?(/b/, 3), v[0], v[0, 3]
end
p "a-b-a".gsub("a") { |x| x.upcase }, "a-b-a".gsub("a", "a" => "z"), "a-b".match(/(b)/)[1], "a-b".match(/b/, 1).to_s
[own, 7, 7.5, Rational(15, 2)].each { |v| p v.floor, v.ceil, v.round, v.truncate, v.floor(-1), v.round(-1), v.ceil(1), v**2, v % 4, v.div(2) }
[own, 6, 1 << 70].each { |v| p v.size, v.bit_length, v[1] }
[own, 3, 2.5, Rational(1, 3)].each { |v| p v.rationalize(Rational(1, 100)) }
3.upto(5) { |x| print x, " " }
5.downto(3) { |x| print x, " " }
1.step(9, 4) { |x| print x, " " }
1.0.step(2.0, 0.5) { |x| print x, " " }
(1..9).step(4) { |x| print x, " " }
puts
p [1, 2, 1].count(1), [1, 2].count, {a: 1}.count, (1..4).count(&:even?), [5, 6][1], [5, 6][0, 1], {a: 1}[:a]
p 255.inspect, 2.5.inspect, /a(.)(.)/.match("xabc")[1, 2], /a(.)/.match("xab")[0]
p File.fnmatch?("*.rb", "a.rb"), String.included_modules.first

class Kid
  LIMIT = 4
  private_constant :LIMIT
  def self.helper = LIMIT
  private_class_method :helper
  attr_accessor :a, :b
  attr_reader :c
  def self.shown = helper
end
kid = Kid.new
kid.a = 1
p kid.a, kid.b, kid.c, Kid.shown
p((Kid.helper rescue "private"), (Kid::LIMIT rescue "hidden"))
