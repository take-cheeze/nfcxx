# A Symbol block naming a method the program defines on a core class (String#blank?, Integer#double) or on Object finds
# it for core values, as a send does: reject(&:blank?) on Strings. A builtin's name still takes the builtin unless the
# class itself overrides it.
class String
  def blank? = strip.empty?
  def size = 99
end

class Integer
  def double = self * 2
end

class Object
  def tagged = "<#{self}>"
end

words = ['a', ' ', '', 'b'].reject(&:blank?)
lens = %w[x yy].map(&:size)
nums = [1, 2, 3].map(&:double)
tags = [1, :s, nil].map(&:tagged)
lengths = [[1], [1, 2]].map(&:size)
[words, lens, nums, tags, lengths]
