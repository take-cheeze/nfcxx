h = Hash.new { |hh, k| hh[k] = [k] }
h[1] << 2
h[3]
h[1]
[h, h.key?(5), h[5], h.size]
