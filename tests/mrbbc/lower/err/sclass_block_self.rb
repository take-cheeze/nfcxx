# A block of a class << self body runs with the body's self, the singleton class, which the lowering does not make: what
# acts on self in it (here an instance variable of it) is refused, as in the body. (define_method is lowered there: a
# singleton method of the object, see define_method_forms.)
class Cfg
  class << self
    %i[a b].each do |n|
      @last = n
    end
  end
end
