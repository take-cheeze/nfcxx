# A value that has no to_i, to_a, concat or each_slice raises a NoMethodError, which a program rescues; eql? of any two values.
class Sub; end
class Other
  def to_i = 3
end
def c(v) = v.to_i rescue "nil"
def d(v)
  v.to_i
rescue NoMethodError
  :none
end
p d(Sub.new), d(Other.new), d("4"), d(nil), d(Sub), d([1]), d({}), d(:a), d(true)
def f(v) = v.to_f
def s(v) = v.to_sym
def a(v) = v.to_a
def h(v) = v.to_h
%i[f s a h].each do |m|
  p((send(m, Sub.new) rescue $!.class))
end
def e(a, b) = a.eql?(b)
x = Sub.new
p e(x, x), e(x, Sub.new), e({ 1 => 2 }, { 1 => 2 }), e({ 1 => 2 }, { 1 => 2.0 }), e(Sub, Sub), e(Sub, Other), e(nil, nil)
def n(v) = v.concat([1])
def k(v) = v.each_slice(2)
%i[n k].each { |m| p((send(m, Sub.new) rescue $!.class)) }
p n([2]), n(["a"])
