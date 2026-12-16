# `A::B = v` defines a constant at a place the lowering does not follow; every read of that name stays a lookup.
module M
  class K
    N = 1
  end
end
$r = [M::K::N]
M::K::N = 2
$r << M::K::N
M::K::P = 3
$r << M::K::P
$r
