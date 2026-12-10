# hashes that grow and are dropped: owned tables, freed by the sweep
total = 0
i = 0
while i < 200_000
  h = {}
  j = 0
  while j < 8
    h[j] = j * i
    j += 1
  end
  total += h.size
  i += 1
end
total
