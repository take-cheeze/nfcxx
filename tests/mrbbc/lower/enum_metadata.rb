module Kernel
  def to_enum(method = :each)
    [self, method]
  end
  alias enum_for to_enum
end

class Sized
  def size
    5
  end
end

[[:a].to_enum, 'abc'.enum_for(:each_byte), [].respond_to?(:size), Object.new.respond_to?(:size), Sized.new.respond_to?(:size)]
