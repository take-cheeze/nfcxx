# send(*a), __send__ and public_send pass the splatted Array's elements without copying the Array first (the
# runtime's mrbbc_ary_cat_arg): the method gets the elements, its rest parameter is an Array of its own, and the
# splatted Array is the program's as before, also when the method changes it.
class C
  def initialize
    @log = []
  end
  attr_reader :log

  def take(*xs)
    xs << :extra
    @log << xs
    xs.size
  end

  def grab(a, b)
    @log << [a, b]
    a
  end

  def clear_it(arr)
    arr.clear
    :cleared
  end

  def run(args)
    send(*args)
  end

  def run2(args)
    r = __send__(*args)
    [r, args]
  end
end

c = C.new
a = [:take, 1, 2]
r = [c.run(a), a, c.run(a)]
b = [:grab, 3, 4]
r << c.run2(b)
shared = [:clear_it, nil]
shared[1] = shared
r << c.send(*shared) << shared
d = [1, 2]
r << [*d, *d] << c.public_send(:grab, *d) << [0, *d, *d]
e = [:grab, 5]
r << c.send(*e, 6) << e
r << c.log
r
