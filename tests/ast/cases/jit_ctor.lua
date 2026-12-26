-- Tables made in loops and fields (docs/notes/ast.md, "Tables made in the loop", "Fields", "Cold code"): constructors whose tables
-- stay in locals of the loop, go into other tables or outlive the loop, table locals that the loop declares and assigns, fields
-- read and written through locals and through elements, branches that run late, and values of other kinds than the ones the loop
-- was compiled for. The machine-code tier makes the tables through the interpreter's own constructor.
local function pairs_of(n)
  local s, m = 0.0, 0
  for i = 1, n do
    local p = {i * 0.5, i * 0.25, 1.0}
    p[3] = p[1] + p[2]
    s = s + p[3]
    local q = {}
    q[1] = i
    q[2] = i + 1
    q[#q + 1] = q[1] + q[2]
    m = m + #q + q[3]
  end
  return s, m
end
print(pairs_of(3))
print(pairs_of(1000))
print(pairs_of(6000))

local function points(n)
  local pts = {}
  for i = 1, n do pts[i] = {i, n - i} end
  local t = 0
  for i = 1, n do
    local p = pts[i]
    t = t + p[1] * 2 - p[2]
  end
  local u = 0
  for i = 1, n do u = u + pts[i][1] + pts[n + 1 - i][2] + #pts[i] end
  return t, u, #pts, pts[n][1], pts[1][2]
end
print(points(1))
print(points(700))
print(points(6000))

local function mixed(n)
  local c, s, w = 0, 0, 0.0
  for i = 1, n do
    local a = {i, i + 1}
    local b = {true, false, nil, a, i, 0.5}
    if b[1] then c = c + 1 end
    if b[2] then c = c + 100 end
    if not b[3] then c = c + 2 end
    s = s + #b + b[4][2] + b[5]
    w = w + b[6]
    local e = {nil, nil}
    local f = {nil, i, nil}
    s = s + #e
    if f[2] == i then c = c + 1 end
  end
  return c, s, w
end
print(mixed(2))
print(mixed(900))

local function records(n, steps)
  local ps = {}
  for i = 1, n do
    ps[i] = {x = i * 1.0, y = 0.0, vx = (i % 7) * 0.5, vy = 1.0, hits = 0, tag = i % 3 == 0}
  end
  for step = 1, steps do
    for i = 1, n do
      local p = ps[i]
      p.x = p.x + p.vx * 0.5
      p.y = p.y + p.vy * 0.5
      if p.y > 1.0 then p.vy = -p.vy p.hits = p.hits + 1 end
      if p.y < 0.0 then p.vy = -p.vy end
      if p.tag then p.hits = p.hits + 2 end
    end
  end
  local acc = {sx = 0.0, sy = 0.0, hits = 0, n = 0}
  for i = 1, n do
    acc.sx = acc.sx + ps[i].x
    acc.sy = acc.sy + ps[i].y
    acc.hits = acc.hits + ps[i].hits
    acc.n = acc.n + 1
  end
  return acc.sx, acc.sy, acc.hits, acc.n
end
print(records(1, 1))
print(records(50, 9))
print(records(3000, 30))

local function keyed(n)
  local s, last = 0.0, nil
  for i = 1, n do
    local p = {b = i, a = i * 0.5, c = 3, i, i + 1, name = false}
    p.b = p.b + 1
    p.a = p.a * 2
    p.d = p.c + 1                -- a field the constructor did not make
    if p.name then s = s + 1000 end
    s = s + p.a + p.b + p.c + p.d + p[1] + p[2]
    last = p
  end
  return s, last.a, last.b, last.c, last.d, last[1], last[2], last.name, #last
end
print(keyed(1))
print(keyed(2000))

local function assigned(n)
  local t = {0}
  local s = 0
  for i = 1, n do
    t = {t[1] + i}
    local p = {1}
    p = {p[1] + i, 2}
    local q = p
    q[2] = q[2] + 1
    s = s + p[1] + p[2] + #q
    if i % 5 == 0 then p = t end
    s = s + p[1]
  end
  return t[1], s
end
print(assigned(4))
print(assigned(3000))

local function garbage(x)
  local u = {x, x, x}
  local v = {k = u}
  return v.k[1] + #u
end
local function outlive(n)
  local keep, s = {}, 0
  for i = 1, n do
    local p = {i, i * 2}
    local r = {id = i, pair = p}
    local v = garbage(i)
    if i % 50 == 0 then keep[#keep + 1] = r end
    s = s + p[2] + v + r.pair[1]
  end
  collectgarbage()
  local t = 0
  for i = 1, #keep do t = t + keep[i].id + keep[i].pair[2] end
  return s, #keep, t
end
print(outlive(49))
print(outlive(5000))

local function grid(n)
  local g = {}
  for i = 1, n do g[i] = {} end
  for i = 1, n do for j = 1, n do g[i][j] = i * j end end
  local s = 0
  for i = 1, n do for j = 1, n do s = s + g[i][j] end end
  local u = 0
  for i = 1, n do u = u + g[i][i] + #g[i] end
  for i = 1, n do g[i][n + 1 - i] = 0.5 end
  local w = 0.0
  for i = 1, n do w = w + g[i][n + 1 - i] + g[i][1] end
  return s, u, w
end
print(grid(1))
print(grid(40))

local function late(n)             -- a branch that runs for the first time long after the loop is compiled
  local ps = {}
  for i = 1, n do ps[i] = {x = i, z = 0} end
  local s = 0
  for i = 1, n do
    local p = ps[i]
    if i > n - 20 then
      p.z = i
      p.w = {i}
      s = s + p.z + p.w[1]
    end
    s = s + p.x
  end
  return s, ps[n].z, ps[1].z, ps[n].w[1], ps[1].w == nil
end
print(late(10))
print(late(5000))

local function kinds(t, n)         -- the elements and fields are of other kinds than the ones the loop was made for
  local r = 0
  for i = 1, n do
    local p = {t[i % 3 + 1], i}
    local q = {v = t.v, w = p}
    r = r + p[1] + p[2] + q.v + q.w[2]
  end
  return r
end
local t = {1, 2, 3, v = 1}
print(kinds(t, 300))
t[2] = 0.5
print(kinds(t, 300))
t.v = 0.25
print(kinds(t, 300))
t[3] = "7"
print(kinds(t, 300))
t[1] = {}
print(pcall(kinds, t, 300))
t[1] = 1
t.v = nil
print(pcall(kinds, t, 300))

local function not_tables(n)       -- an element that is not a table where the others are
  local ps = {}
  for i = 1, n do ps[i] = {i} end
  ps[n - 1] = n
  local s = 0
  for i = 1, n do
    local p = ps[i]
    s = s + p[1]
  end
  return s
end
print(pcall(not_tables, 400))
local function not_fields(n)
  local ps = {}
  for i = 1, n do ps[i] = {v = {i}} end
  ps[n - 1].v = nil
  local s = 0
  for i = 1, n do s = s + ps[i].v[1] end
  return s
end
print(pcall(not_fields, 400))

local function meta(n)             -- metatables: a field that is there is written in place, the others go to the metamethods
  local log, got = 0, 0
  local mt = {__newindex = function(t, k, v) log = log + v end, __index = function(t, k) got = got + 1 return 5 end}
  local t = setmetatable({x = 1}, mt)
  local s = 0
  for i = 1, n do
    t.x = t.x + 1
    t.y = i
    s = s + t.x + t.y
    local p = setmetatable({i}, mt)
    p.z = 2
    s = s + p[1] + p[2]
  end
  return s, log, got, t.x, rawget(t, "y")
end
print(meta(3))
print(meta(500))

local function removed(n)          -- fields set to nil and added again, and a field that is never there
  local t, c = {}, 0
  for i = 1, n do
    if i % 3 == 0 then t.k = nil else t.k = i end
    if t.k then c = c + 1 end
    if t.none then c = c + 1000 end
    t["f" .. (i % 4)] = i
  end
  return c, t.k, t.f0, t.f1, t.f2, t.f3
end
print(removed(7))
print(removed(900))

local function shared(n)           -- a slot that a table and a number share in two branches
  local s = 0
  for i = 1, n do
    if i % 2 == 0 then local t = {i, 1} s = s + t[1] + t[2] else local m = i * 2 s = s + m end
    if i % 3 == 0 then local m = 0.5 s = s + 1 else local u = {5} s = s + u[1] end
  end
  return s
end
print(shared(5))
print(shared(4000))

local function strings(n)          -- values the code does not make: the statement is the interpreter's
  local names, c = {}, 0
  for i = 1, n do
    local r = {i, "n" .. i % 10}
    names[i] = r
    if #r == 2 then c = c + 1 end
  end
  return c, names[1][2], names[n][2], #names
end
print(strings(3))
print(strings(600))
