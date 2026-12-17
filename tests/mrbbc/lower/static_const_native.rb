# --closed-native names core constants that exist at the start; a read of one is one global, in every scope.
module Wrap
  def self.kinds = [Integer, String, Symbol]
  class Inner
    def self.kind = String
  end
end
[Wrap.kinds, Wrap::Inner.kind, Integer.to_s, (Missing rescue :missing)]
