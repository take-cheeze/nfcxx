# A module's constant is not visible to a class until the include runs, and a constant of an included module defined later is.
$r = []
module Consts
  K = :k
end
class User
  def k = K
  def l = L
end
begin
  User.new.k
rescue NameError
  $r << :before_include
end
class User
  include Consts
end
$r << User.new.k
module Consts
  L = :l
end
$r << User.new.l
class Other
  def k = K
end
begin
  Other.new.k
rescue NameError
  $r << :other_undef
end
$r
