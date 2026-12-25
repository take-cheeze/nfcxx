class Holder
  def source = 1
  def size = 9
  def reverse = 8
end
Regexp.class_eval do
  def twice = source * 2
end
String.class_eval { def back = reverse + size.to_s }
Holder.class_eval { def three = source + size }
p(/ab/.twice, "xyz".back, Holder.new.three)
module Sm
  def via = source + "!"
end
Regexp.include(Sm)
p(/q/.via)
