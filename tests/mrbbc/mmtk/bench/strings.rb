# short-lived strings with owned buffers (the sweep frees each buffer)
n = 0
i = 0
while i < 1_000_000
  s = "item" + i.to_s
  n += s.size
  i += 1
end
n
