# Unqualified constants read in a class method: the lexical scopes innermost first (Outer::Inner, then Outer), then the top
# level. A name none of them defines is a NameError.
TOP_LEVEL = "top"

module Outer
  LEVEL = "outer"
  OUTER_ONLY = "outer-only"

  class Inner
    LEVEL = "inner"

    def self.read_level
      LEVEL
    end

    def self.read_outer_only
      OUTER_ONLY
    end

    def self.read_top
      TOP_LEVEL
    end

    def self.read_missing
      MISSING_EVERYWHERE
    end
  end
end
