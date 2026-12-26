-- Loops that read table elements into locals and sums (docs/notes/ast.md, "Table elements"): the array part of tables of integers
-- and of floats, in loops of the main chunk and in functions that take the tables as arguments.
local N = 200000
local ai, af = {}, {}
for i = 1, N do ai[i] = i % 97 af[i] = i * 0.5 end

local function sum(t, n)           -- a sum of elements
  local s = 0
  for i = 1, n do s = s + t[i] end
  return s
end
local function dot(a, b, n)        -- two tables, a float accumulator
  local s = 0.0
  for i = 1, n do s = s + a[i] * b[i] end
  return s
end
local function maxof(t, n)         -- an element read into a local, then compared
  local m = t[1]
  for i = 2, n do
    local x = t[i]
    if x > m then m = x end
  end
  return m
end
local ts, td, tm = 0, 0.0, 0
for r = 1, 20 do
  ts = ts + sum(ai, N)
  td = td + dot(af, af, N) + dot(ai, af, N)
  tm = tm + maxof(ai, N) + maxof(af, N)
end
print(ts, td, tm)

local h, w = 0, 0.0                -- the same in the main chunk, with a store
for r = 1, 20 do
  for i = 2, N do
    h = h + ai[i] - ai[i - 1]
    w = w + af[i] * 0.25
  end
end
print(h, w)
local p = {}
for i = 1, N do p[i] = 0 end
for r = 1, 10 do
  for i = 2, N do p[i] = p[i - 1] + ai[i] end
end
print(p[N], p[N // 2])
