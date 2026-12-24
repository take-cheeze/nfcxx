# the positional count of a lambda with keyword parameters (mrbbc_lambda_arity), and one as a define_method body
def t; yield; rescue ArgumentError => e; e.message; end
def kb(k: 0) = yield(1)
l = lambda { |a, k: 1| [a, k] }
m = ->(a, b = 2, k:) { [a, b, k] }
j = ->(k:, z:, y: 1) { k }
s = ->(*a, k: 1) { [a, k] }
class D
  define_method(:kk, ->(a, k: 2) { [a, k] })
end
r = [l.call(1), l.call(1, k: 3), t { l.call }, t { l.call(1, 2) }, t { l.call(1, 2, k: 3) }, t { l.call(1, z: 3) }]
r << kb(k: 5) { |x, k: 7| [x, k] } << l[4, k: 9] << t { l[] }
r << m.call(1, k: 5) << t { m.call(k: 1) } << t { m.call(1) } << t { m.call(1, 2, 3, k: 1) } << t { m.(1, 2, 3) }
r << t { j.call(1) } << t { j.call(k: 1) } << j.call(k: 1, z: 2) << s.call(1, 2, k: 3) << s.call
r << D.new.kk(1) << D.new.kk(1, k: 3) << t { D.new.kk } << t { D.new.kk(1, 2) }
r << [1, 2].map(&l) << [l.arity, m.arity, j.arity, s.arity, l.lambda?]
n = 10
c = ->(x, k: n) { x + k + n }
r << c.call(1) << c.call(1, k: 2) << t { c.call }
r
