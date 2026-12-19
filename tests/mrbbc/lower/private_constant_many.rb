# private_constant with more than 14 names (a splat of an Array: concurrent-ruby's Promises hides ~30 classes)
class Box
  class C0; end
  class C1; end
  class C2; end
  class C3; end
  class C4; end
  class C5; end
  class C6; end
  class C7; end
  class C8; end
  class C9; end
  class C10; end
  class C11; end
  class C12; end
  class C13; end
  class C14; end
  class C15; end
  class C16; end
  class C17; end
  private_constant :C0, :C1, :C2, :C3, :C4, :C5, :C6, :C7, :C8, :C9, :C10, :C11, :C12, :C13, :C14, :C15, :C16, :C17
  def self.make = C3.new.class.name
end
seen = begin; Box::C5; rescue NameError; :private; end
[seen, Box.make, Box.constants.include?(:C1)]
