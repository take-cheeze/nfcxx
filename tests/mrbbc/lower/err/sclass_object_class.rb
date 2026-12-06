# A class opened in the class << body of an object (not of self in a class body): refused, only a class's singleton class
# keeps classes (mrbbc_class_singleton).
o = Object.new
class << o
  class Inner; end
  def inner = Inner
end
o.inner
