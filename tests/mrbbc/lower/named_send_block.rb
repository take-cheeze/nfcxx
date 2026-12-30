# NAMED_BLK: a builtin that runs a block, sent with one under a name known at run time and with arguments: the iterations
# with an argument, inject and reduce, sub and gsub, a Hash's fetch, delete and merge. A count the builtin does not take is
# mruby's ArgumentError (CORE_ARITY) with a block too.
def t
  yield
rescue ArgumentError, NotImplementedError, NoMethodError => e
  [e.class, e.message]
end
a = [1, 2, 3, 4, 5]
h = { a: 1, b: 2 }
m = [:each_slice, :each_cons, :each_with_object, :inject, :reduce, :gsub, :sub, :fetch, :step, :upto, :delete, :merge, :map,
     :each, :each_with_index, :min_by, :downto, :select, :update]
out = []
r = []
a.__send__(m[0], 2) { |x| r << x }
a.__send__(m[1], 4) { |x| r << x }
(1..5).__send__(m[0], 3) { |x| r << x }
out << r
out << t { a.__send__(m[0], 2, 3) { |x| r << x } } << t { a.__send__(m[1], *[2, 3]) { |x| r << x } }
out << a.__send__(m[2], []) { |x, o| o << x * 2 } << t { a.__send__(m[2], 1, 2) { |x, o| o } }
out << a.__send__(m[3], 10) { |s, x| s + x } << a.__send__(m[4]) { |s, x| s * x } << a.__send__(m[3], 10, :+) { |s, x| s * x }
out << (1..4).__send__(m[3], 2) { |s, x| s * x } << h.__send__(m[3], 0) { |s, (_, v)| s + v } << [].__send__(m[3]) { |s, x| s + x }
out << "abcb".__send__(m[5], "b") { |x| x.upcase } << "abcb".__send__(m[6], "b") { |x| x.upcase } << "abcb".__send__(m[5], "b", "-") { |x| x.upcase }
out << t { "abc".__send__(m[6], "b", "c", "d") { |x| x } }
out << h.__send__(m[7], :zz) { |k| [k, 3] } << h.__send__(m[7], :a) { |k| 3 } << h.__send__(m[7], :zz, 2) { |k| 3 }
r = []
out << 1.__send__(m[8], 7, 3) { |i| r << i } << 1.__send__(m[9], 3) { |i| r << i } << 3.__send__(m[16], 1) { |i| r << i } << r
out << t { 1.__send__(m[9], 3, 4) { |i| r << i } }
d = { a: 1 }
out << d.__send__(m[10], :q) { |k| [:none, k] } << d.__send__(m[10], :a) { |k| 0 } << d
out << h.__send__(m[11], { b: 5, c: 6 }) { |k, x, y| [k, x, y] } << h
out << { a: 1 }.__send__(m[18], { a: 2 }) { |_, x, y| x + y }
out << a.__send__(m[12]) { |x| x * 2 } << a.__send__(m[17]) { |x| x.odd? } << a.__send__(m[15]) { |x| -x }
out << t { a.__send__(m[12], 3, 4) { |i| i } } << t { a.__send__(m[13], 3, 4) { |i| i } } << t { a.__send__(m[14], 3, 4) { |i| i } }
# the block handed on as a parameter (&block), with no argument and with one
def dynamic_call(target, name, *args, &block) = target.__send__(name, *args, &block)
out << dynamic_call([], m[12]) { 42 } << dynamic_call([1, 2], m[12]) { |x| x * 2 } << dynamic_call([1, 2, 3], m[2], []) { |x, o| o << x }
# a break out of the block, and an error raised in it
out << a.__send__(m[3], 0) { |s, x| break [:stopped, s] if x > 3; s + x }
out << t { a.__send__(m[3], 0) { |s, x| raise ArgumentError, "at #{x}" if x > 3; s + x } }
out
