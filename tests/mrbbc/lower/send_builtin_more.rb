# NAMED_MORE: a builtin of two or more arguments sent by a name known only at run time, with the arguments written out or
# splatted (`a.public_send(name, *args)`): the runtime calls the builtin's entry by the name and the count. A method of
# the program under a builtin's name (Stack#insert) is found first, and a name with no builtin of the count is refused.
# The .want is the pinned mruby's run with send and public_send as __send__.
class Stack
  def initialize = @items = []
  def insert(at, *values) = [:own_insert, at, values]
  def fetch(key, default) = [:own_fetch, key, default]
end
def t
  yield
rescue NotImplementedError, NoMethodError, ArgumentError, IndexError => e
  [e.class, e.message]
end
names = %i[insert fill slice values_at fetch [] []= sub gsub tr center index between? push dig concat unshift]
two = [0, 5]
out = []
out << [1].public_send(names[0], *two) << [1].public_send(names[0], *[0, 5, 6]) << [1].send(names[0], 1, 7)
out << [1].__send__(names[0], *two) << [1, 2, 3].public_send(names[1], *[9, 1]) << [1, 2, 3].public_send(names[1], 9, 1, 1)
out << [1, 2, 3, 4].public_send(names[2], *[1, 2]) << [1, 2, 3, 4].send(names[3], *[0, 2, 3])
out << [1, 2].public_send(names[4], *[9, :none]) << { a: 1 }.public_send(names[4], :b, 2) << [1, 2, 3].public_send(names[5], 1, 2)
ary = [1, 2, 3]
out << ary.public_send(names[6], *[0, :x]) << ary.public_send(names[6], 1, 2, [:y]) << ary
out << "hello".public_send(names[7], *%w[l L]) << "hello".send(names[8], "l", "L") << "hello".public_send(names[9], *%w[el ip])
out << "hi".public_send(names[10], *[6, "*"]) << "hello".public_send(names[11], "l", 3) << 2.public_send(names[12], *[1, 3])
out << [1].public_send(names[13], *[2, 3, 4]) << { a: { b: [7, 8] } }.public_send(names[14], *[:a, :b, 1])
out << [3].public_send(names[16], *[1, 2])
# the splatted Array is the receiver: the builtin changes it while it runs
same = [0, :v]
out << same.public_send(names[0], *same) << same
# the program's own method of the name, and a receiver that has no builtin of it
st = Stack.new
out << st.public_send(names[0], *[1, 2, 3]) << st.public_send(names[4], *[:k, :d]) << t { 5.public_send(names[0], *two) }
out << t { nil.public_send(names[1], 1, 2) }
out
