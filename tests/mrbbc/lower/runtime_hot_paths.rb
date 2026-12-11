# The runtime's fast paths of interpolation, <<, is_a?, ===, include?, [] and Object's operators
# (docs/notes/mrbbc-pathb-speed.md, "Interpolation, operator lookups and send caches") give the general paths' answers.
r = []
# interpolation: each evaluation is a new String that grows from its literal, whatever its parts are
class Named
  def to_s = "named"
end
big = 2**40
parts = []
3.times do |i|
  s = "a#{i}b#{-i - 7}#{:sym}#{nil}#{big}#{-big}#{1.5}#{true}#{Named.new}#{'str'}"
  s << "!"
  parts << s
end
r << parts << parts[0].equal?(parts[1]) << parts[2].frozen?
w = "x"
v = "#{w}"
v << "y"
r << w << v << "#{w}#{w}" << "#{}"
# String#<< of a String, itself included, and of an Integer
t = +"ab"
t << t << "c"
t << 100
r << t << t.size
# is_a? of Strings and Arrays, === of a case/when, include? of a list of words
module Mark; end
r << "s".is_a?(String) << "s".is_a?(Object) << "s".is_a?(Array) << "s".is_a?(Mark)
r << [1].is_a?(Array) << [1].is_a?(Object) << [1].is_a?(String) << [1].is_a?(Enumerable)
kinds = ["s", 1, :y, nil, [2], 2.5, "t"].map do |x|
  case x
  when "s" then :s
  when String then :string
  when 1 then :one
  when :y then :sym
  when nil then :nil
  when Array then :array
  else :other
  end
end
r << kinds
words = %w[alpha beta gamma]
r << words.include?("beta") << words.include?("delta") << words.include?(nil) << [1, "1", :a].include?(:a) << [].include?("")
# Array#[] and x[0] of Arrays, Hashes and Strings
a = [5, 6, 7]
h = { "k" => 1, 2 => :two }
d = Hash.new(0)
r << a[0] << a[-1] << a[3] << a[-4] << [][0] << h["k"] << h[2] << h["none"] << d["none"] << "str"[0]
# Object's own == (a top-level def), defined after comparisons that found none
r << (nil == :x) << (:x == :y)
def ==(other) = :object_eq
r << (nil == :x) << (:x == :y)
r
