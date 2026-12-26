-- Loops that grow tables (docs/notes/ast.md, "Allocation and safe points"): an append one past the end, an append at #t + 1, an
-- append under a condition, and the loops that read the three tables back.
local N = 2000000
local a, b, c = {}, {}, {}
for i = 1, N do a[i] = i % 97 end
for i = 1, N do b[#b + 1] = i * 0.5 end
local n = 0
for i = 1, N do
  if i % 3 ~= 0 then n = n + 1 c[n] = i end
end
local s, w = 0, 0.0
for i = 1, N do s = s + a[i] w = w + b[i] end
for i = 1, n do s = s + c[i] end
print(s, w, n, #a, #b, #c)
