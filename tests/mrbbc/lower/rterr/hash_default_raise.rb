h = Hash.new { |hh, k| raise "no #{k}" }
h[7]
