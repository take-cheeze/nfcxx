# inject and reduce with a Symbol that names a builtin of one argument (respond_to?, start_with?, drop, key?, is_a?) call
# it on the accumulator, as they call an operator or a method of the program.
class IbnK; def x; end; def plus(o); [self.class, o]; end; end
o = IbnK.new
h1 = {a: 1}
h2 = {b: 2}
r = [[o, :x].inject(:respond_to?), [:x].inject(o, &:respond_to?), [:nope].inject(o, :respond_to?), [1, 2, 3].inject(:+),
 [[1], [2]].inject(:+), [o, 5].inject(:plus), [3, 1].inject(:<=>), ["ab", "a"].inject(:start_with?), [[1, 2, 3], 1].inject(:drop),
 [h1, :a].inject(:key?), [o, IbnK].inject(:is_a?), %w[a b c].inject("x", :+)]
r
