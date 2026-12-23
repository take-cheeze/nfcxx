# ARY_INCLUDE's assumption broken by a def: the program defines include? on Array, so a literal array's include? is the
# program's and the array is made (ary_include_is_core; ary_include_fuse.rb is the fused path). A def on another class of the
# program (Bag) does not turn the rule off, and is called for its instances.
class Array
  def include?(x) = [:own, size, x]
end
class Bag
  def include?(x) = :bag
end
def words(x) = %w[alpha beta].include?(x)
def far(x) = [:a, 1].include?(x.to_s)
r = [words("beta"), words(nil), far(:a), Bag.new.include?(1)]
r
