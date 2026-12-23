# super(...) with arguments inside blocks passes the method's block, however deep the blocks are (stripe's add_accessors
# had a super three blocks deep). Compiled with --mruby41; the .want is CRuby's.
class Base
  def get(*a, &b) = b ? [a, b.call] : [a, :none]
end
class Sub < Base
  def get(*a)
    out = []
    [1].each { out << super(*a) }
    [1].each { [2].each { out << super(1) } }
    [1].each { [2].each { [3].each { out << super(*a) } } }
    [1].each { [2].each { [3].each { [4].each { out << super() } } } }
    out
  end
  def none(x) = [1].each { [2].each { [3].each { return get(x) } } }
end
result = [Sub.new.get(7) { :blk }, Sub.new.get(8), Sub.new.none(9)]
result
