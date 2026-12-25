# &:name blocks of core methods whose names the program's classes define too, the in-place ones included
class Q # its methods make the names program methods
  def flatten! = 1; def sort! = 1; def uniq! = 1; def compact! = 1; def reverse! = 1; def shuffle! = 1; def flatten = 1; def uniq = 1; def compact = 1; def reverse = 1; def sort = 1; def clear = 1; def strip! = 1; def upcase! = 1; def downcase! = 1; def squeeze! = 1; def capitalize! = 1; def swapcase! = 1; def lstrip! = 1; def rstrip! = 1; def chomp! = 1; def succ! = 1; def next! = 1; def invert = 1; def keys = 1; def values = 1; def rehash = 1
end
def t(name)
  yield
rescue NotImplementedError => e
  puts "#{name}: #{e.message}"
end
a = [[2], [1, 1], nil]
t("flatten!") { p a.dup.tap(&:flatten!) }
t("flatten") { p [a.dup].map(&:flatten) }
t("compact!") { p a.dup.tap(&:compact!) }
t("reverse!") { p a.dup.tap(&:reverse!) }
t("sort!") { p [3, 1, 1].tap(&:sort!) }
t("uniq!") { p [3, 1, 1].tap(&:uniq!) }
t("shuffle!") { p [1].tap(&:shuffle!) }
t("clear") { p [1].tap(&:clear) }
%w[flatten uniq compact reverse sort].each { |n| t(n) { p [[1, 1]].map(&n.to_sym) } }
t("strip!") { p " ab ".dup.tap(&:strip!) }
t("lstrip!") { p " ab ".dup.tap(&:lstrip!) }
t("rstrip!") { p " ab ".dup.tap(&:rstrip!) }
t("upcase!") { p "ab".dup.tap(&:upcase!) }
t("swapcase!") { p "ab".dup.tap(&:swapcase!) }
t("squeeze!") { p "aab".dup.tap(&:squeeze!) }
t("succ!") { p "ab".dup.tap(&:succ!) }
t("reverse!") { p "ab".dup.tap(&:reverse!) }
t("h compact!") { p({ a: nil, b: 1 }.tap(&:compact!)) }
t("invert") { p [{ a: 1 }].map(&:invert) }
t("keys") { p [{ a: 1 }].map(&:keys), [{ a: 1 }].map(&:values) }
t("clear") { p({ a: 1 }.tap(&:clear), "a".dup.tap(&:clear)) }
class Q # its methods make the names program methods
  def flatten! = 1; def shuffle! = 1; def upcase! = 1; def downcase! = 1; def capitalize! = 1; def swapcase! = 1; def squeeze! = 1
end
p [[1], [2, [3]]].tap(&:flatten!), [1].tap(&:shuffle!)
a = [[1, [2]]]
p a.flatten!(1), a, [1].flatten!
p "ab".dup.tap(&:upcase!), "AB".dup.tap(&:downcase!), "ab".dup.tap(&:capitalize!), "aB".dup.tap(&:swapcase!), "aab".dup.tap(&:squeeze!)
s = "aabb".dup
p s.squeeze!("a"), s.upcase!, s.upcase!, s
p [1, [2, [3, [4]]]].flatten(2), [[1, [2]]].flatten(0), [1, [2, [3]]].flatten(-1), [[1]].flatten(nil), [3].flatten!(1)
