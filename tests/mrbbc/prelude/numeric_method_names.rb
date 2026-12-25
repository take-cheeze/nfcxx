# frozen_string_literal: true

# methods of Numeric whose names other core classes have (ActiveSupport's core_ext/numeric/bytes.rb)
class Numeric
  def bytes = self
  alias :byte :bytes
  def kilobytes = self * 1024
end
p 140.bytes, 2.kilobytes, 1.5.bytes, "ab".bytes, 3.byte
