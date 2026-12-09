# --prune-uncalled (prune_uncalled_to_sym.flags) prunes nothing in a program that makes a Symbol at run time: hidden is
# called only by a name built from Strings.
class Box
  def hidden = :found
end
name = %w[hid den].join.to_sym
Box.new.__send__(name)
