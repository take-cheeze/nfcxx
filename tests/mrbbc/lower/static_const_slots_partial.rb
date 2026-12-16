# Only the constants --static-const-only lists have a slot; the others (and A::B of a class that has none) take the lookup.
module Cfg
  LISTED = 1
  UNLISTED = 2
  class Sub
    LISTED2 = 3
    OTHER = 4
  end
end
def listed = [Cfg::LISTED, Cfg::UNLISTED, Cfg::Sub::LISTED2, Cfg::Sub::OTHER]
$r = [listed]
module Cfg
  LISTED = 10
  UNLISTED = 20
  class Sub
    LISTED2 = 30
    OTHER = 40
  end
end
$r << listed
$r
