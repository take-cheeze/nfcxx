# frozen_string_literal: false

# const_get by a computed name in a method of a module that classes extend: the class, its ancestors and what they include (ActiveModel's validates)
module Vd
  class PresV; end
  class LenV; end
  module CM
    def val(*a) = a.each { |key| begin; p const_get("#{key}V"); rescue NameError => e; p e.message; end }
  end
end
class Bs; extend Vd::CM; include Vd; val "Pres"; end
class Sb < Bs; val "Len", "Zed"; end
module Ot; class PresV; end; end
class S2 < Bs; val "Pres"; end
def ee(f) = f.respond_to?(:external_encoding) ? f.external_encoding : 1
class Zs; def external_encoding = 3; end
p ee(Zs.new)
