module Dc
  refine Object do
    def dclone = clone
  end
  refine Symbol do
    def dclone = self
  end
  refine Integer do
    def dclone = self
  end
  refine Array do
    def dclone
      k = clone
      k.clear
      each { |v| k << v.dclone }
      k
    end
  end
end
module Unused
  refine String do
    def shouted = upcase
  end
end
using Dc
module Work
  class W
    def run(x) = x.dclone
  end
end
a = [1, :b, [2, "s"]]
b = Work::W.new.run(a)
p b, b.equal?(a), b[2].equal?(a[2]), 3.dclone, b[2][1].equal?(a[2][1])
begin
  "x".shouted
rescue NoMethodError
  puts "none"
end
begin
  using 3
rescue TypeError => e
  puts e.message
end
module Sub
  refine Regexp do
    def -(rhs); /[#{source}&&[^#{rhs.source}]]/n.freeze end
  end
end
module In
  module Pat
    using Sub
    R = /a-z/n - /x/n
  end
end
p In::Pat::R.match?("x"), In::Pat::R.match?("b"), 5 - 3
