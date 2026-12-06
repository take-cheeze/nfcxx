# A return in the block of define_method returns the defined method's value (the block is the method's body, a lambda's
# return), and a return in a block within that body leaves the defined method too (CRuby; the pinned mruby gives a
# LocalJumpError for the nested one)
class A
  define_method(:m) { |x| return x * 2 if x > 0; -1 }
  [:g].each { |n| define_method(n) { [1].each { return 1 }; 2 } }
end
a = A.new
r = [a.m(3), a.m(0), a.__send__(:g), [1, 2].map { |v| a.m(v) }]
r
