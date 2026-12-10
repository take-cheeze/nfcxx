-- Loops for the JIT's counters (tests/ast/run.sh; docs/notes/ast.md, "JIT counts"): integer and float loops, nested loops, if/elseif,
-- while, repeat, break, float comparisons (ucomisd, with a jump on parity before the one on the result), // and %, and a helper call
-- (^). The counts of their instructions must agree with callgrind's, address by address.
local s, f = 0, 0.0
for i = 1, 30000 do
  if i % 3 == 0 then s = s + i
  elseif i % 5 == 1 then s = s - 1
  else s = s + 2 end
  for j = 1, 4 do
    if j == 3 then break end
    s = s + j // 2
  end
end
local x, n = 0.5, 0
while x < 4000.0 do
  x = x * 1.0001 + 0.01
  if x > 10.0 and x <= 20.0 then n = n + 1 end
  f = f + x ^ 0.5
end
local k = 0
repeat
  k = k + 1
  if k % 7 == 0 then f = f - 1.5 end
until k >= 20000
print(s, n, k, string.format("%.3f", f))
