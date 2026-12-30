# SET_SMALL: Array#-, #&, #|, difference, union, intersection, intersect? and uniq of Arrays that hold instances of a
# program class. Up to 32 elements the pinned mruby searches in order and asks the element == (#| and union ask eql?, and
# no hash), so a class with == alone (Eq) is found; past that it compares by hash and eql?. The calls made are part of
# the answer. (A class with eql? and hash and no == is in eql_hash_keys.rb: the runtime finds its instances by those at
# any size, as CRuby does, and the pinned mruby only past 32 elements.)
$log = []
class Eq
  attr_reader :n
  def initialize(n) = @n = n
  def ==(o) = ($log.push([:eq, n, o.is_a?(Eq) ? o.n : o]); o.is_a?(Eq) && n == o.n)
  def inspect = "E#{n}"
end
class Key
  attr_reader :n
  def initialize(n) = @n = n
  def eql?(o) = ($log.push([:eql, n, o.is_a?(Key) ? o.n : o]); o.is_a?(Key) && n == o.n)
  def hash = ($log.push([:hash, n]); n.hash)
  def inspect = "K#{n}"
end
class Both < Eq
  def eql?(o) = ($log.push([:eql, n]); o.is_a?(Both) && n == o.n)
  def hash = n.hash
  def inspect = "B#{n}"
end
def t(name)
  $log = []
  r = yield
  [name, r, $log]
end
e = [Eq.new(1), Eq.new(2), Eq.new(1)]
k = [Key.new(1), Key.new(2), Key.new(1)]
b = [Both.new(1), Both.new(2)]
out = []
out << t(:sub) { e - [Eq.new(1)] } << t(:and) { e & [Eq.new(1), Eq.new(3)] } << t(:or) { e | [Eq.new(2), Eq.new(3)] }
out << t(:difference) { e.difference([Eq.new(2)], [Eq.new(3)]) } << t(:union) { e.union([Eq.new(3)]) }
out << t(:intersection) { e.intersection([Eq.new(1)]) } << t(:intersect) { e.intersect?([Eq.new(2)]) }
out << t(:intersect_longer) { [Eq.new(2)].intersect?(e) } << t(:uniq) { e.uniq } << t(:uniq_bang) { x = e.dup; [x.uniq!, x] }
out << t(:key_or) { k | [Key.new(2)] } << t(:key_union) { k.union([Key.new(3)]) }
out << t(:both_sub) { b - [Both.new(1)] } << t(:both_or) { b | [Both.new(1)] }
# values of the core classes beside them, and an element that is no instance
out << t(:mixed) { [1, "a", Eq.new(1), :s, nil] - ["a", Eq.new(1), nil] } << t(:other_recv) { [1, 2] - [Eq.new(1)] }
out << t(:no_obj) { [1, 2, 2, "a"] - [2] }
# past 32 elements: hash and eql?
many = (1..40).map { |i| Key.new(i) }
r = t(:large) { (many - (3..36).map { |i| Key.new(i) }).size }
out << [r[0], r[1], r[2].map(&:first).uniq.sort]
big_e = (1..40).map { |i| Eq.new(i) }
r = t(:large_eq) { (big_e - (1..40).map { |i| Eq.new(i) }).size }
out << [r[0], r[1], r[2].size]
# an == that changes the Arrays while they are searched
class Cut < Eq
  def ==(o) = ($list.clear; super)
end
$list = [Cut.new(1), Cut.new(2), Cut.new(3)]
out << t(:cut) { ($list - [Cut.new(2)]).size }
out
