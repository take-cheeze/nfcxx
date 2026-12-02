# Hash#fetch: a present key gives its value, a missing key gives the block's value for the key (or the default).
h = { "a" => 1, "b" => 2 }
[h.fetch("a") { |k| k + "!" }, h.fetch("z") { |k| k + "?" }, h.fetch("b", 9), h.fetch("q", 9), h.fetch("a") { 0 }]
