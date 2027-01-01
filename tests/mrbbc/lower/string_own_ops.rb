# STR_OWN_OP: ==, != and < of two Strings are the builtin's, made in place, until the program defines the operator in
# String itself; from then on the program's method is called, by the operators, a `when` of a literal and the builtins
# that compare with == (include?, index, delete, count, assoc, Array#== and Hash#==), as the pinned mruby does. eql?,
# hash keys, <=> and the operators the program has not defined stay the builtin's.
$log = []
def t(name)
  $log = []
  r = yield
  [name, r, $log]
end
s = "a"
s2 = "b"
w = %w[a b c]
out = []
# before the methods exist: the builtin's
out << t(:before) { [s == s2, s != s2, s < s2, s == "a", w.include?("b"), (case s when "a" then 1 else 2 end)] }
class String
  def ==(o) = ($log.push(:eq); o.is_a?(String) && bytes == o.bytes)
  def <(o) = ($log.push(:lt); (self <=> o) == -1)
end
out << t(:lit_lit) { "a" == "a" } << t(:var_var) { s == s2 } << t(:var_lit) { s == "a" } << t(:lit_var) { "a" == s }
out << t(:neq) { s != s2 } << t(:neq_lit) { s != "b" } << t(:lt) { s < s2 } << t(:lt_lit) { s < "b" } << t(:gt) { s > s2 } << t(:le) { s <= s2 }
out << t(:include) { w.include?("b") } << t(:index) { w.index("b") } << t(:delete) { x = w.dup; x.delete("a"); x }
out << t(:count) { w.count("a") } << t(:ary_eq) { ["a"] == ["a"] } << t(:ary_eq_var) { [s] == [s] } << t(:hash_eq) { { 1 => "a" } == { 1 => "a" } }
out << t(:key) { { 1 => "a" }.key("a") } << t(:assoc) { [["a", 1]].assoc("a") } << t(:rassoc) { [[1, "a"]].rassoc("a") }
out << t(:case) { case s when "a" then 1 else 2 end } << t(:case2) { case s when "x", "a" then 1 else 2 end }
out << t(:hash_key) { { "a" => 1 }["a"] } << t(:eql) { s.eql?("a") } << t(:equal) { s.equal?(s) } << t(:cmp) { s <=> s2 }
out << t(:sort) { %w[b a].sort } << t(:max) { %w[b a].max } << t(:start) { s.start_with?("a") } << t(:sym) { :a == :a }
out << t(:int_str) { 1 == "a" } << t(:nil_str) { nil == "a" } << t(:in_lit) { %w[a b].include?(s) } << t(:rindex) { w.rindex("c") }
out << t(:minus) { w - ["b"] } << t(:and) { w & ["b"] } << t(:uniq) { %w[a a].uniq } << t(:intersect) { w.intersect?(["c"]) }
out << t(:find_index) { w.find_index("c") } << t(:member) { w.member?("c") } << t(:chr) { "abc"[1] == "b" } << t(:other) { s == 1 }
# a subclass's own operator comes first, and super reaches String's
class Name < String
  def ==(o) = ($log.push(:name_eq); super)
end
out << t(:sub) { Name.new("a") == "a" } << t(:sub_arg) { "a" == Name.new("a") } << t(:sub_in) { [Name.new("a")].include?("a") }
out
