# respond_to?(:call) of builtin values and a program object: a Proc and a lambda answer true; true, nil, an
# Integer, a String and an object without call false, and an object of a class that defines call true.
class Callee
  def call; :called; end
end
class Plain; end
def capture(&b) b end
values = [capture { 1 }, lambda { 2 }, true, nil, 3, "s", :sym, [1], {a: 1}, Plain.new, Callee.new]
values.map { |v| v.respond_to?(:call) }
