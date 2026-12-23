# Array methods and Array subclasses
module SI
  def new(*args, &block)
    super(*args, &block)
  ensure
    $n = 1
  end
end
module AN
  def compare_and_set(a, b) = 3
end
module Conc
  class Mut
    extend SI
    include AN
    def initialize(value = nil)
      super()
      @value = value
    end
    def get = @value
  end
  Impl = case
         when $zz
           class CA
             include AN
           end
           CA
         else
           Mut
         end
  private_constant :Impl
  class AR < Impl
    def to_s = "x#{get}"
  end
  def self.mk(a, b = 1) = lambda { |q, m = nil, &blk| q }
  GL = AR.new(mk(:WARN))
end
p Conc::GL.get.call(5)
p Conc::AR.new.get
