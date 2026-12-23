def m; l = lambda { |x| return x * 2 }; l.call(3) + 1; end
def y2; yield 1, 2; end
def take(&b) b; end
r = []
l = lambda { |a, b = 5| [a, b] }
r << l.call([1, 2]) << l.arity << l.lambda? << l.(1, 2) << l[7]
begin; l.call; rescue ArgumentError => e; r << e.message; end
begin; l.call(1, 2, 3); rescue ArgumentError => e; r << e.message; end
v = lambda { |a, *b| [a, b] }
begin; v.call; rescue ArgumentError => e; r << e.message; end
r << v.call(1, 2, 3)
pr = proc { |a, b| [a, b] }
r << pr.call(1) << pr.call([3, 4]) << pr.lambda?
pn = Proc.new { |a, b| [a, b] }
r << pn.call(1) << pn.lambda?
z = lambda { 9 }
begin; z.call(1); rescue ArgumentError => e; r << e.message; end
r << z.call << m
r << y2(&lambda { |a, b| a + b })
k = 10
c = lambda { |a| a + k }
r << c.call(1) << [1, 2].map(&c)
t = take(&lambda { |a| a })
r << t.lambda?
begin; t.call; rescue ArgumentError => e; r << e.message; end
r
