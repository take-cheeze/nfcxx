# CONST_NARROW: a program with its own const_missing has no closed constants, const_get or not.
module Lazy
  SEEN = []
  def self.const_missing(name)
    SEEN << name
    const_set(name, name.to_s.downcase)
  end
  def self.get = Nope
end
[Lazy.get, Lazy.const_get(:Nope), Lazy.const_get(:Other), Lazy::Other, Lazy::SEEN]
