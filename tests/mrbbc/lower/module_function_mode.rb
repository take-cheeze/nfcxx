# A bare module_function: the defs after it are module functions (public singleton, private instance) until public.
module Util
  module_function
  def twice(x) = x * 2
  def thrice(x) = twice(x) + x
  public
  def plain = 7
end
r = Util.twice(4) + Util.thrice(2)
r += Util.respond_to?(:plain) ? 1000 : 0
r += Util.respond_to?(:twice) ? 10 : 0
r
