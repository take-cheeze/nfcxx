# short-lived small objects: a pair per iteration, nothing kept
sum = 0
i = 0
while i < 3_000_000
  pair = [i, i + 1]
  sum += pair[1] - pair[0]
  i += 1
end
sum
