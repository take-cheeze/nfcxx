# define_method takes the class body's default visibility, in the body and in a block of it; define_singleton_method is public
class Vis
  define_method(:open1) { :open1 }
  private
  define_method(:hidden1) { :hidden1 }
  %i[hidden2].each { |n| define_method(n) { n } }
  define_singleton_method(:cls) { :cls }
  public
  %i[open2].each { |n| define_method(n) { [n, hidden1, __send__(:hidden2)] } }
end
def try
  yield
rescue NoMethodError
  :private
end
v = Vis.new
r = [v.open1, try { v.hidden1 }, try { v.__send__(:hidden2) }, try { v.public_send(:hidden2) }, v.__send__(:open2), Vis.cls]
r
