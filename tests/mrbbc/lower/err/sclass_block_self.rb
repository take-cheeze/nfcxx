# A block of a class << self body runs with the body's self, the singleton class, which the lowering does not make: a self
# call in it (here define_method) is refused, as in the body.
class Cfg
  class << self
    %i[a b].each do |n|
      define_method(n) { n }
    end
  end
end
