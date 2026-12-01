h = Hash.new { |hh, k| k * 10 }
[h[2], h.key?(2), h.size, h[3]]
