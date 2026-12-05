# private_constant of a name that is not a constant of the class: CRuby's NameError (the pinned mruby has no
# private_constant, see the .want).
class Vault
  KEY = 1
  private_constant :KEY, :NOPE
end
