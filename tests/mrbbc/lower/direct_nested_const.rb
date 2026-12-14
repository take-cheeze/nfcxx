# A nested class read through its outer constant: the class fact threads
# through GETCONST/GETMCNST, so `new` binds its initialize and the instance
# fact binds the method send.
module Outer
  class Inner
    def initialize(v)
      @v = v
    end

    def value
      @v
    end
  end
end

def build(n)
  Outer::Inner.new(n).value
end

build(41) + Outer::Inner.new(1).value
