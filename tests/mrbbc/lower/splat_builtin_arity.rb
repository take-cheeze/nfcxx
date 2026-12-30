# CORE_ARITY: a builtin called with a count of arguments that its method does not take is mruby's ArgumentError, where
# the count is only known when the call runs: a splat (SPLAT_COUNTS; of more than the four counts lowered too) and a send
# of a name known at run time, with a splat or without. (Each block holds a few more values than the call, for the
# registers the splat's elements go to.)
def t
  yield
rescue ArgumentError, NotImplementedError, NoMethodError => e
  [e.class, e.message]
end
a = [1, 2, 3, 4]
s = "hello"
h = { a: 1 }
none = []
two = [0, 5]
three = [1, 2, 3]
five = [1, 2, 3, 4, 5]
six = [1, 2, 3, 4, 5, 6]
out = []
out << t { [a.first(*two), 1, 2, 3, 4, 5] } << t { [a.last(*two), 1, 2, 3, 4, 5] } << t { [a.first(*five), 1, 2, 3, 4, 5, 6] }
out << t { [a.first(*six), 1, 2, 3, 4, 5] } << t { [a.take(*two), 1, 2, 3, 4, 5] } << t { [a.drop(*two), 1, 2, 3, 4, 5] }
out << t { [a.rotate(*two), 1, 2, 3, 4, 5] } << t { [a.join(*two), 1, 2, 3, 4, 5] } << t { [a.include?(*two), 1, 2, 3, 4, 5] }
out << t { [a.min(*three), 1, 2, 3, 4, 5] } << t { [a.flatten(*two), 1, 2, 3, 4, 5] } << t { [a.size(*two), 1, 2, 3, 4, 5] }
out << t { [s.split(*three), 1, 2, 3, 4, 5] } << t { [s.index(*three), 1, 2, 3, 4, 5] } << t { [5.between?(*three), 1, 2, 3, 4, 5] }
out << t { [5.to_s(*two), 1, 2, 3, 4, 5] } << t { [h.key?(*two), 1, 2, 3, 4, 5] }
out << t { [a.include?(*none), 1, 2, 3, 4, 5] }
# a count the builtin takes still runs
out << t { [a.first(*none), a.first(*[2]), s.index(*["l", 3]), 5.between?(*[1, 6]), 1, 2] }
# a name known at run time: the count alone, and a splat
names = [:first, :last, :take, :join, :include?, :size, :reverse]
names.each do |m|
  out << t { a.__send__(m, *two) } << t { a.__send__(m, *three) } << t { a.__send__(m, 1, 2) } << t { a.__send__(m, 1, 2, 3) }
end
[:split, :index, :length, :upcase].each { |m| out << t { s.__send__(m, *three) } << t { s.__send__(m, 1, 2, 3) } }
[:key?, :size, :keys].each { |m| out << t { h.__send__(m, *three) } << t { h.__send__(m, 1, 2, 3) } }
[:between?, :to_s, :abs].each { |m| out << t { 5.__send__(m, *three) } << t { 5.__send__(m, 1, 2, 3) } }
[:begin, :include?].each { |m| out << t { (1..3).__send__(m, *three) } << t { (1..3).__send__(m, 1, 2, 3) } }
out << t { a.__send__(names[0], 2) } << t { a.__send__(names[4], *[3]) }
out
