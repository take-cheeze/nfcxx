# Array.new(size) with a block: the block gives each element from its index (0 is an empty array).
[Array.new(3) { |i| i * 2 }, Array.new(2) { {} }, Array.new(0) { 1 }, Array.new(4) { |i| i > 1 ? "e#{i}" : nil }]
