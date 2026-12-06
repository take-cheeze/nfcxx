# define_method is a method of a class or module: on an instance it is NoMethodError
class Plain
  def make
    define_method(:x) { 1 }
  end
end
Plain.new.make
