# A break in a define_method body itself leaves the defined method with its value, as a return does (CRuby's; the body is a
# lambda body); a break in a block within the body leaves the call that took that block. A block value used as the body
# (define_method(:m, &b)) breaks out of the defined method too.
class Loop
  define_method(:first_big) do |xs|
    found = xs.each { |x| break x if x > 10 }
    break :none if found == xs
    found * 2
  end
  [:early].each { |n| define_method(n) { |x| break x + 1 if x.odd?; x } }
  def self.from_block(&b) = define_method(:via_block, &b)
  from_block { |v| break v * 2 if v > 1; v }
end
l = Loop.new
r = [l.first_big([1, 20, 3]), l.first_big([1, 2]), l.__send__(:early, 3), l.__send__(:early, 4), l.via_block(1), l.via_block(5)]
r
