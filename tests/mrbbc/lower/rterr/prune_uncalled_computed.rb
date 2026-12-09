# --prune-uncalled (prune_uncalled_computed.flags): a send of a name computed as a String reaches a pruned body, which raises
# NoMethodError (PRUNE_UNCALLED); --prune-uncalled=strict prunes nothing here.
class Box
  def hidden = :found
end
Box.new.__send__(%w[hid den].join)
