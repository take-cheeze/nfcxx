mrbbc: a method whose block returns from it (`xs.each { |x| return x }`) is no longer taken to give only what its own last expression gives; `r.nil?` on its result could be answered wrongly.
