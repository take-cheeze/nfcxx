# A class or module defined in a module is a constant of whatever includes it: ::Name and A::Name find it through
# Object's and A's ancestors, as the unqualified name does (rpg-maker-clone's XP engine includes RGSS into Object, and
# The .want is CRuby's run (mruby does not find Holder::Sprite).
# game scripts write ::Sprite).
module Gfx
  class Sprite
    def hi = :sprite
  end
  module Tools
    N = 3
  end
end
class Object
  include Gfx
end
module Extra
  class Tool
    def hi = :tool
  end
end
class Holder
  include Extra
end
class Mine < ::Sprite
end
r = [::Sprite.new.hi, Object::Sprite.new.hi, Holder::Tool.new.hi, ::Tools::N, Mine.new.hi,
     (Holder::Nope rescue :none)]
r
