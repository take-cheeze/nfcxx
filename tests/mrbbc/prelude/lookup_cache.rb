# lookups that are kept: a call site that kept an object finds what the object's extend brings, a second extend and a def in the
# module change it again, long names that no class has are asked again after a def, and many classes keep their own methods
class Page
  def title = "page"
  def long_name_of_a_method_that_only_some_pages_have? = false
end
module Loud; def title = super.upcase; def only = :loud; end
module Twice; def title = super * 2; end
def title(o) = o.title
def ask(o, n) = o.respond_to?(n)
def try(o) = o.only
a = Page.new; b = Page.new
p title(a), title(b), title(a), (begin; try(a); rescue NoMethodError => e; e.name; end)
a.extend(Loud)
p title(a), title(b), try(a), (begin; try(b); rescue NoMethodError => e; e.name; end)
a.extend(Twice)
p title(a), title(b)
b.extend(Loud, Twice)
p title(b), try(b)
module Loud; def title = super + "!"; end
p title(a), title(b), title(Page.new)
3.times { o = Page.new; r = title(o); o.extend(Twice); p [r, title(o)] }
name = :a_method_name_that_is_longer_than_the_kept_text_of_a_missing_lookup_which_no_one_has_yet?
mid = :a_missing_name_of_thirty_chars
2.times { p ask(a, name), ask(a, mid), ask([], name), ask([], mid) }
class Object; def a_missing_name_of_thirty_chars = 1; end
class Page; def a_method_name_that_is_longer_than_the_kept_text_of_a_missing_lookup_which_no_one_has_yet? = 1; end
p ask(a, name), ask(a, mid), ask([], name), ask([], mid)
# more lookups than the table has places
kinds = Array.new(300) { |i| Class.new(Page) { define_method(:title) { i }; define_method(:"m#{i % 7}") { i * 2 } } }
sums = Array.new(3) { kinds.sum { |k| o = k.new; title(o) + (0..6).sum { |j| o.respond_to?(:"m#{j}") ? o.public_send(:"m#{j}") : 0 } } }
p sums
# methods of the runtime's prelude, by names made at run time and operators
p %w[sum tally each_slice each_cons minmax].map { |m| [3, 1, 2].public_send(m, *(m.start_with?("each") ? [2] : [])).then { |v| v.respond_to?(:to_a) && !v.is_a?(Hash) ? v.to_a : v } }
p [1, 2, 3].inject(:+), [6, 2].inject(:&), [1, 2].map(&:itself), [[1], [2]].inject(:+), [2, 3].inject(:**)
# a clone has the object's modules and singleton methods of its own from then on
module Named; def who = :named; def other = :other; end
one = Page.new; one.extend(Named)
def one.mine = :one
two = one.clone
3.times { p [one.who, two.who, one.mine, two.mine] }
def two.who = :two
def one.other = :ones
p [one.who, two.who, one.other, two.other], one.respond_to?(:absent), two.respond_to?(:absent)
module Named; def absent = :now; def who = :renamed; end
p [one.who, two.who, one.absent, two.absent]
two.singleton_class.send(:remove_method, :who)
p two.who
self.extend(Named)
2.times { p who, absent, self.other }
def self.who = :top
p who, self.who
# the first extend of an object a call site has seen, and of one that none has
class Leaf; def tag = :leaf; def ==(o) = o.is_a?(Leaf); end
module Tagged; def tag = [:tagged, super]; def ==(o) = :mine; end
out = []
leaf = Leaf.new
6.times do |i|
  leaf.extend(Tagged) if i == 3
  out << leaf.tag << (leaf == leaf)
end
fresh = Leaf.new.extend(Tagged)
[fresh, Leaf.new, fresh, leaf, Leaf.new].each { |x| out << x.tag << (x == x) }
p out
# methods and classes made and dropped while others stay in use, across collections
stay = Leaf.new
sums = Hash.new(0)
2000.times do |i|
  k = Class.new(Leaf) { define_method(:tag) { i } }
  one = Leaf.new
  one.define_singleton_method(:tag) { -i }
  sums[:k] += k.new.tag; sums[:one] += one.tag; sums[stay.tag] += 1
  GC.start if i % 250 == 0
end
p sums
