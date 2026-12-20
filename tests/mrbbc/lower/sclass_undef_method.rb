# undef_method in a `class << obj` body: of a singleton method, and of a builtin the singleton class inherits (singleton.rb's
# `undef_method :extend_object` in `class << Singleton`)
module Mx
  def self.zap = 1
  def self.keep = 2
end
class << Mx
  undef_method :zap
  private
  undef_method :extend_object
end
r1 = begin; Mx.zap; rescue NoMethodError; :zap_undefined; end
[r1, Mx.keep]
