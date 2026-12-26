-- Tables built in loops (docs/notes/ast.md, "Tables made in the loop"): a constructor whose table stays in a local of the loop, a
-- table of pairs filled with constructors, and the loop that reads the pairs back through a local.
local N = 1000000
local s = 0.0
for i = 1, N do
  local p = {i * 0.5, i * 0.25, 1.0}
  p[3] = p[1] + p[2]
  s = s + p[3]
end
local pts = {}
for i = 1, N do pts[i] = {i, N - i} end
local t = 0
for i = 1, N do
  local p = pts[i]
  t = t + p[1] * 2 - p[2]
end
local m = 0
for i = 1, N do
  local q = {}
  q[1] = i
  q[2] = i + 1
  m = m + #q
end
print(s, t, m, #pts)
