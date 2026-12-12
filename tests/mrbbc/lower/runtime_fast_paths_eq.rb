# The runtime's fast paths of ==, include?, ===, !, size and is_a? for Strings, Arrays and Integers (value_eq, mrbbc_str_one,
# mrbbc_regex_send, mrbbc_send0, mrbbc_reflect, docs/notes/mrbbc-pathb-speed.md) give the answers of the general paths.
r = []
# Array#include? and index: Strings, Integers, a Bignum, Floats, nil and Arrays as elements and arguments
a = ["x", "yz", 3, 2**70, 2.0, nil, [1, "a"], :s]
r << a.include?("yz") << a.include?("y") << a.include?(3) << a.include?(3.0) << a.include?(2**70) << a.include?(2)
r << a.include?(nil) << a.include?([1, "a"]) << a.include?([1, "b"]) << a.include?(:s) << a.include?("s")
r << a.index("x") << a.index(2.0) << a.index(4) << (a == a.dup) << ([1, "a"] == [1, "a"]) << ([1, "a"] == [1, "b"])
r << [1, 2].include?(1.0) << ["", "a"].include?("") << [].include?(nil)
# String#include? (the search: the first byte, then the rest)
s = "abcabcabd"
r << s.include?("abd") << s.include?("abe") << s.include?("") << s.include?("d") << s.include?("abcabcabd") << s.include?("abcabcabdx")
r << "".include?("") << "".include?("a") << "aaab".include?("aab") << "ab".include?("b") << "$@&".include?("@")
r << s.index("abd") << s.index("ca", 3) << s.index("x") << s.index("") << s.index("b", 9)
# case/when (===) of Strings, and of other values against a String
def kind(x)
  case x
  when "(", ")" then :paren
  when "" then :empty
  when String then :string
  when 1, 2 then :small
  when Symbol then :sym
  else :other
  end
end
r << kind("(") << kind(")") << kind("") << kind("((") << kind(1) << kind(3) << kind(:a) << kind(nil) << kind(1.0)
r << ("ab" === "ab") << ("ab" === :ab) << (String === "ab") << (Array === "ab")
# ! and the sizes
r << !nil << !false << !0 << !"" << ![] << "héllo".bytesize << "abc".size << [1, 2].length << {a: 1}.size << :sym.size
# is_a? of Strings and Arrays, and of other values
class Mine; end
r << "a".is_a?(String) << "a".is_a?(Object) << "a".is_a?(Array)
r << [].is_a?(Array) << [].is_a?(Object) << [].is_a?(String) << [].is_a?(Mine) << "a".is_a?(Mine)
r << Mine.new.is_a?(String) << Mine.new.is_a?(Object) << 1.is_a?(String) << nil.is_a?(Array) << {}.is_a?(Object)
r
