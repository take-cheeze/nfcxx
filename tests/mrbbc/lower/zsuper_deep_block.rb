# super with no arguments three and more blocks deep in a method: the method's parameters, keywords and block
class Base
  def f(*a, **k)
    [a, k.to_a, block_given? ? yield : nil]
  end
end
class Sub < Base
  def f(x, y = 2, *r, z, k: 1)
    out = []
    [1].each do
      [2].each do
        [3].each do
          out << super
          y = 7
          [4].each { out << super }
        end
      end
    end
    out
  end
end
[Sub.new.f(1, 9), Sub.new.f(1, 2, 3, 4, 5, k: 6) { :blk }]
