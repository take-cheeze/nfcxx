# lambda { } with a return in its body: the return leaves the lambda (not the method that made it), also from a block within
# the body, through an ensure, and when the lambda runs after its creator has returned
$log = []
def walk(xs)
  seen = []
  visit = lambda do |x|
    seen << x
    return :leaf unless x.is_a?(Array)
    x.each { |y| visit.call(y) }
    :node
  end
  r = xs.map { |x| visit.call(x) }
  [seen, r, :after]
end
def first_even(xs)
  f = lambda do
    xs.each { |x| return x if x.even? }
    nil
  end
  [f.call, :done]
end
def guarded
  g = lambda do
    begin
      return 1
    ensure
      $log << :ensure
    end
  end
  [g.call, :kept]
end
def maker
  lambda { |v| return v * 2 }
end
[walk([1, [2, [3]], 4]), first_even([1, 3, 6, 8]), first_even([1]), guarded, $log, maker.call(21)]
