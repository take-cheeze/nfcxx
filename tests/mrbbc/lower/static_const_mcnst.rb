# A::B of a receiver that is a class the program defines only by `class`/`module` reads B's slot; a rebound receiver, a constant
# read before its definition and one reassigned later behave as the lookup does.
module Outer
  class Inner
    VAL = 1
    class Deep
      VAL = :deep
    end
  end
  CONST = :c
end
$r = []
def probe = Outer::Late
def deep = Outer::Inner::Deep::VAL
$r << Outer::Inner::VAL << deep << Outer::CONST
begin
  probe
rescue NameError
  $r << :late_undef
end
module Outer
  Late = :late
end
$r << probe
class Outer::Inner
  VAL = 2
end
$r << Outer::Inner::VAL
Alias = Outer
$r << Alias::CONST << Alias::Inner::VAL
module Outer
  Inner = :rebound
end
$r << Outer::Inner
$r
