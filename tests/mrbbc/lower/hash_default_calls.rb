calls = []
h = Hash.new { |hh, k| calls << k; hh[k] = [k] }
h[1]
