# A return in the block of define_method is the defined method's return (the block's own return: no refusal in the block),
# while define_method itself is not lowered; a return in a block within that body is refused.
class A
  define_method(:f) { |x| return x * 2 if x > 1; 0 }
  [:g].each { |n| define_method(n) { [1].each { return 1 }; 2 } }
end
A.new.f(2)
