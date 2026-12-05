# private_constant of a value that is neither a Symbol nor a String: CRuby's TypeError (the pinned mruby has no
# private_constant, see the .want).
class Vault
  KEY = 1
  private_constant 3
end
