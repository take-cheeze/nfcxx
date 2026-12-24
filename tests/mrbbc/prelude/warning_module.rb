# the Warning module: categories and Kernel#warn
$stderr = $stdout
p Warning.categories, Warning[:experimental], Warning[:performance]
begin
  Warning[:nope]
rescue ArgumentError => e
  puts e.message
end
warn "plain", "two"
warn "hidden", category: :deprecated
Warning[:deprecated] = true
warn "shown", category: :deprecated
Warning.warn("direct\n")
Warning.warn("direct\n", category: :experimental)
p Warning[:deprecated], Warning.class, defined?(Warning)
