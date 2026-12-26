# respond_to? of a core value by a name made at run time, which --literal-respond-to refuses
p "a".respond_to?(:upcase)
p "a".respond_to?(["down", "case"].join) # (not a literal the lowering can join)
