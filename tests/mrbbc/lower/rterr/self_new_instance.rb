# A self call of new in an instance method: self is not a class, so it is mruby's NoMethodError.
class Maker
  def make
    new(1)
  end
end
Maker.new.make
