# A constant made private by private_constant, read with an explicit scope: CRuby's NameError (the pinned mruby has no
# private_constant, see the .want).
class Vault
  KEY = 1
  private_constant :KEY
end
Vault::KEY
