class A
  def a1; 1; end
  def a2; 2; end
  def a3; 3; end
  def self.cm1; :c1; end
  def self.cm2; :c2; end
  names = %i[a2 a3]
  undef_method(*names)
  private_class_method(*%i[cm1 cm2])
end
[A.new.respond_to?(:a1), A.new.respond_to?(:a2), A.new.respond_to?(:a3), (A.cm1 rescue :private), (A.cm2 rescue :private)]
