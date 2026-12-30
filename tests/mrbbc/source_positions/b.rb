r = outer
locs = caller_locations(0)
bt = begin
  boom
rescue ArgumentError => e
  e.backtrace
end
# an exception's places are made when they are first asked for: after a second raise, in a copy, after set_backtrace
def lazy
  kept = begin
    boom
  rescue ArgumentError => e
    e
  end
  again = begin
    raise kept
  rescue ArgumentError => e
    e
  end
  copy = kept.dup
  set = begin
    boom
  rescue ArgumentError => e
    e
  end
  set.set_backtrace(["z:1"])
  locs = begin
    boom
  rescue ArgumentError => e
    e.backtrace_locations.map { |l| l.lineno }
  end
  [again.backtrace, copy.backtrace, kept.backtrace.equal?(kept.backtrace), set.backtrace, locs]
end
[r, in_block, rescued, locs.map { |l| l.lineno }, bt, lazy]
