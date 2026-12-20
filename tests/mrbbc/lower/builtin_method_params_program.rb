# The program's own methods win over the table, and a class of the program finds Object's and Kernel's.
class Integer
  def double(a, b = 1); self * 2; end
  def to_f; 1.5; end
end
class Foo
  def to_s(x); x; end
  def size(*a); 0; end
end
class Bar < Array
  def first; 1; end
end
r = []
r << Integer.public_instance_method(:double).arity << Integer.public_instance_method(:double).parameters
r << Integer.public_instance_method(:to_f).arity << Integer.public_instance_method(:to_f).owner
r << Foo.public_instance_method(:to_s).arity
r << Foo.public_instance_method(:size).parameters
r << Foo.public_instance_method(:inspect).owner << Foo.public_instance_method(:inspect).arity
r << Foo.public_instance_method(:nil?).owner
r << Foo.new.method(:to_s).arity << Foo.new.method(:is_a?).arity << Foo.new.method(:is_a?).parameters
r << Bar.public_instance_method(:first).arity
r << Bar.public_instance_method(:last).parameters
begin
  Foo.public_instance_method(:to_f)
rescue NameError => e
  r << e.class
end
begin
  Foo.new.method(:nope)
rescue NameError => e
  r << e.class
end
r
