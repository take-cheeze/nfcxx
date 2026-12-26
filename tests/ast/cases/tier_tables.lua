-- Table elements read by compiled code (docs/notes/ast.md, "Table elements"): the array part of tables passed to kernels, held by
-- upvalues and globals, and live in loops; holes, the hash part, metatables and values that are not numbers go to the interpreter.
local function show(...)
  local t = table.pack(...)
  for i = 1, t.n do
    local v = t[i]
    if math.type(v) == "float" then t[i] = string.format("%.14g", v) else t[i] = tostring(v) end
  end
  print(table.concat(t, " "))
end

local N = 300
local ai, af, mixed = {}, {}, {}
for i = 1, N do ai[i] = (i * 37) % 101 af[i] = i * 0.25 mixed[i] = i % 3 == 0 and i * 0.5 or i end

local function sum(t, n) local s = 0 for i = 1, n do s = s + t[i] end return s end
local function fsum(t, n) local s = 0.0 for i = 1, n do s = s + t[i] end return s end
local function dot(a, b, n) local s = 0 for i = 1, n do s = s + a[i] * b[i] end return s end
local function maxof(t, n)
  local m = t[1]
  for i = 2, n do
    local x = t[i]
    if x > m then m = x end
  end
  return m
end
local function at(t, k) return t[k] end
local function at2(t, k) return t[t[k]] + 1 end
local function inner(t, i) return t[i] * 2 end
local function outer(t, n) local s = 0 for i = 1, n do s = s + inner(t, i) end return s end
local up = ai
local function viaup(n) local s = 0 for i = 1, n do s = s + up[i] end return s end
gtab = af
local function viaglobal(n) local s = 0 for i = 1, n do s = s + gtab[i] end return s end

for r = 1, 4 do
  show(sum(ai, N), sum(af, N), sum(mixed, N), fsum(ai, N), fsum(af, N), fsum(mixed, N))
  show(dot(ai, ai, N), dot(ai, af, N), dot(af, af, N), dot(mixed, mixed, N), maxof(ai, N), maxof(af, N), maxof(mixed, N))
  show(at(ai, 1), at(af, N), at(mixed, 3), at2(ai, 5), outer(ai, N), outer(af, N), viaup(N), viaglobal(N))
end

-- what compiled code leaves to the interpreter: a key outside the array part, a hole, another kind of value, a metatable
show(at(ai, 0), at(ai, N + 1), at(ai, -1), at(ai, 2^53), pcall(at, ai, nil))
show(pcall(sum, ai, N + 1))
local holes = {1, 2, nil, 4}
show(pcall(sum, holes, 4), at(holes, 3), at(holes, 4))
local strs = {1, "2", 3, "x"}
show(sum(strs, 3), pcall(sum, strs, 4), at(strs, 4), at(strs, 2))
local bools = {true, false, 3}
show(at(bools, 1), at(bools, 2), pcall(sum, bools, 3))
local hash = {[1] = 5, [2] = 6, [10] = 7, x = 8}
show(at(hash, 1), at(hash, 10), at(hash, "x"), at(hash, 3), pcall(sum, hash, 2))
local meta = setmetatable({1, 2, 3}, {__index = function(t, k) return k * 100 end})
show(sum(meta, 3), sum(meta, 5), at(meta, 9), at(meta, 2), at(meta, 0))
local fkeys = {10, 20, 30}
show(at(fkeys, 2.0), pcall(at, fkeys, 2.5), at(fkeys, "2"))
show(pcall(at, 5, 1), pcall(at, "abc", 1), pcall(at, nil, 1), pcall(sum, 7, 3))

-- a table that changes between the calls, and while a loop runs
local grow = {}
for i = 1, 50 do grow[i] = i end
show(sum(grow, 50))
for i = 51, 100 do grow[i] = i * 1.5 end
show(sum(grow, 100), maxof(grow, 100))
grow[60] = nil
show(pcall(sum, grow, 100))
grow[60] = "60"
show(sum(grow, 100))
up = af
show(viaup(N))
up = nil
show(pcall(viaup, N))
up = ai
gtab = {1, 2, 3}
show(viaglobal(3), pcall(viaglobal, 4))
gtab = "str"
show(pcall(viaglobal, 2))
gtab = af

-- loops of the main chunk: reads into locals, a store beside them, a table that the loop grows
local h, w, c = 0, 0.0, 0
for i = 2, N do
  h = h + ai[i] - ai[i - 1]
  w = w + af[i] * 0.25 + ai[i]
  local x, y = ai[i], af[i]
  if x > y then c = c + 1 end
end
show(h, w, c)
local p = {}
for i = 1, N do p[i] = 0 end
for i = 2, N do p[i] = p[i - 1] + ai[i] end
show(p[N], p[N // 2])
local q, last = {1}, 0
for i = 2, 200 do
  q[i] = q[i - 1] + i
  last = q[i]
end
show(last, #q)
local m2 = 0
for i = 1, N do
  local v = mixed[i]
  m2 = m2 + v
end
show(m2)
local cnt = 0
for i = 1, N + 5 do
  local v = ai[i]
  if v then cnt = cnt + 1 end
end
show(cnt)
