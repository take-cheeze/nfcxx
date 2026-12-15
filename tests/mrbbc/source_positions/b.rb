r = outer
locs = caller_locations(0)
bt = begin
  boom
rescue ArgumentError => e
  e.backtrace
end
[r, in_block, rescued, locs.map { |l| l.lineno }, bt]
