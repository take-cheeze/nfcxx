# `class << self; private :new; end`: new with arguments, keywords and a block
def t(n) = begin; p [n, yield]; rescue Exception => e; p [n, e.class, e.message]; end
class A
  class << self
    private :new
    def instance = @instance ||= new(3)
    def subclasses = super.sort_by(&:name)
  end
  attr_reader :v
  def initialize(v) = @v = v
end
class C < A; end
class B < A
  public_class_method :new
end
t(1) { A.instance.v }
t(2) { C.instance.v }
t(5) { B.new(1).v }
t(6) { A.subclasses }
t(7) { A.send(:new, 5).v }
t(8) { A.respond_to?(:new) }
