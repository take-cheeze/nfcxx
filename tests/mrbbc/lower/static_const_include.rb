# A module's constant is read through a class that includes it, and through the class it is included in by a subclass.
module Consts
  K = :k
  class Inner
    V = 3
  end
end
class User
  include Consts
  def k = K
  def v = Inner::V
end
class Sub < User
  def k2 = K
end
module Consts
  L = :l
end
class User
  def l = L
end
[User.new.k, User.new.v, Sub.new.k2, User.new.l]
