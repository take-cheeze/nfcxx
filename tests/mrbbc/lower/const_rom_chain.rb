# CONST_ROM: constants of immediate values as static nodes linked in place (mrbbc_setconst_rom, the lit run's SETCONST_ROM),
# and the lists that change after: a private_constant of one, a set of another value, a reopened body
TOP_A = 1
TOP_B = nil
class K
  A = 1
  B = 2
  C = true
  D = false
  E = nil
  F = -7
  G = 1 << 20
  H = "str"
  I = 4
  J = 5
  private_constant :B
end

class K
  L = 10
  M = 11
  def self.b = B
end

module Mod
  X = 100
  Y = 200
  Z = 300
  W = 400
end

r = [TOP_A, TOP_B, K::A, K.b, K::C, K::D, K::E, K::F, K::G, K::H, K::I, K::J, K::L, K::M]
r << (begin; K::B; rescue NameError; :private_b; end)
r << [Mod::X, Mod::Y, Mod::Z, Mod::W]
r << K.const_defined?(:M) << K.const_get(:L)
r
