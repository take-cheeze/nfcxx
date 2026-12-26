# frozen_string_literal: true

# send, __send__ and public_send of a core method's name, with every form of arguments
class Q
  def initialize = @i = [1, 2]
  def at2(...) = @i.__send__(:[], ...)
  def at3(*a, &b) = @i.send(:[], *a, &b)
  def at4(n, *a, &b) = @i.public_send(n, *a, &b)
  def at5(n, *a) = @i.__send__(n, *a)
end
q = Q.new
p q.at3(0), q.at4(:[], 0, 1), q.at5(:[], 0, 1), q.at5(:[], 0)
p q.at2(0)
p q.at4(:fetch, 7) { |x| x * 2 }
begin
  q.at4(:zork, 1)
rescue NoMethodError
  p :no_method
end
class Q
  def []=(k, v)
    @i.send(:[]=, k, v)
  end
  def [](...) = @i.public_send(:[], ...)
end
q[1] = 9
p q[1], q[0, 2], q[-1], q.at4(:fetch, 1) { 0 }
