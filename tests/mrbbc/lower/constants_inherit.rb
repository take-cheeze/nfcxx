TOP = 1
class Base
  B = 3
end
class CL < Base
  A = 2
  H = {"a" => lambda { 1 }}
  R = []
  constants.each do |const|
    R << const
  end
end
module M
  Z = 1
end
class CM
  include M
  Q = 1
end
[CL::R.sort, CL.constants.sort, Base.constants, CM.constants.sort, M.constants, Object.constants.include?(:TOP), CL.constants.include?(:TOP), CL.constants(false).sort]
