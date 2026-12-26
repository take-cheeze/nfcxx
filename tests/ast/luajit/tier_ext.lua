-- The 3.0 syntax in hot code that the tiers compile (docs/notes/luajit.md, "The tiers"): `??`, compound assignment to a computed
-- key (the key is evaluated once, into a hidden slot) and reads of a named vararg. The output is the interpreter's.
local function show(...) print(...) end

-- `??` on numbers: the left value is never nil, the right one is not evaluated
local calls = 0
local function side(x) calls = calls + 1 return x end
local function co(x, d) return (x ?? d) + 1 end
local function co2(x) return x ?? side(7) end
local function nothing() end
local function covoid(d) return (nothing() ?? d) * 2 end
for r = 1, 3 do
  show(co(1, 2), co(1.5, 2), co(0, 2.5), co2(3), co2(-0.0), covoid(4), covoid(1.5), calls)
  show(pcall(co, false, 2), pcall(co, nil, 2), co(nil, 2.5), pcall(co, nil, nil))
end
local s = 0
for i = 1, 2000 do s = s + (i ?? side(1)) + ((i * 0.5) ?? 1.0) end
show(s, calls)

-- `??` of a table element: nil gives the other value
local a = {}
for i = 1, 100 do a[i] = i % 7 ~= 0 and i or nil end
local n, m = 0, 0.0
for i = 1, 100 do
  if (a[i] ?? 0) > 50 then n = n + 1 end
  if (a[i] ?? -1) < 0 then m = m + 0.5 end
end
show(n, m)
local f = {}
for i = 1, 60 do f[i] = i * 0.25 end
f[30] = nil
local c1, c2 = 0, 0
for i = 0, 70 do
  if (f[i] ?? 100.5) > 99.0 then c1 = c1 + 1 end
  if (f[i] ?? 7.5) == 7.5 then c2 = c2 + 1 end
end
show(c1, c2)
local dflt = setmetatable({}, {__index = function(t, k) return k * 2 end})
for i = 1, 20, 2 do rawset(dflt, i, i) end
local c3 = 0
for i = 1, 40 do
  if (dflt[i] ?? 1000) < 1000 then c3 = c3 + (dflt[i] ?? 1000) end
end
show(c3)
local mixed = {1, 2.5, "x", true, false, 6}
local c4 = 0
for r = 1, 50 do
  for i = 1, 8 do
    local e = mixed[i] ?? 0
    if e == 0 then c4 = c4 + 1 end
    if (mixed[i] ?? 0) == "x" then c4 = c4 + 100 end
  end
end
show(c4)

-- compound assignment to a computed key: the key is evaluated once
local hist = {}
for i = 1, 16 do hist[i] = 0 end
for i = 1, 5000 do hist[i % 16 + 1] += i % 3 end
local t = 0
for i = 1, 16 do t = t + hist[i] * i end
show(t)
local fl = {}
for i = 1, 8 do fl[i] = 0.5 end
for i = 1, 3000 do
  fl[i % 8 + 1] *= 1.0001
  fl[(i * 3) % 8 + 1] -= i % 2
end
show(string.format("%.9f %.9f", fl[1], fl[8]))
calls = 0
local cnt = {0, 0, 0, 0}
for i = 1, 400 do cnt[side(i % 4 + 1)] += 2 end
show(cnt[1], cnt[2], cnt[3], cnt[4], calls)
local grow = {}
for i = 1, 300 do grow[i // 3 + 1] = (grow[i // 3 + 1] ?? 0) + i end
for i = 1, 300 do grow[i // 3 + 1] += 1 end
show(#grow, grow[1], grow[50], grow[101])
local watched = setmetatable({}, {__index = function() return 10 end, __newindex = function(t, k, v) rawset(t, k, v + 1) end})
for i = 1, 30 do watched[i % 5 + 1] += i end
show(watched[1], watched[2], watched[5])
show(pcall(function() local z = {} for i = 1, 10 do z[i + 1] += 1 end end))
local bits = {0, 0, 0}
for i = 1, 999 do bits[i % 3 + 1] |= 1 << (i % 40) bits[(i + 1) % 3 + 1] ~= i end
show(bits[1], bits[2], bits[3])

-- reads of a named vararg: no table is built
local function count(...args) return args.n end
local function sum(n, ...args)
  local s, big = 0, 0
  for i = 1, n do
    if args[i % args.n + 1] > 2 then big = big + 1 end
    if args[i] then s = s + 1 end
    if args[1] > args[2] then s = s + args.n end
  end
  return s, big
end
show(count(), count(1, nil, 3), count(nil, nil))
show(sum(3000, 1, 5, 2, 7, 3), sum(3000, 5.5, 0.5, 2.5), sum(300, 9, 1))
show(pcall(sum, 300, 1, "x", 3))
show(pcall(sum, 300, 1, nil, 3))
local function pick(n, ...v)
  local c, d = 0, 0.0
  for i = 1, n do
    if (v[i % 5 + 1] ?? 0) > 1 then c = c + 1 end
    if (v[i] ?? 0.5) == 0.5 then d = d + 0.5 end
    if v[2] ~= v[1] then c = c + v.n end
  end
  return c, d
end
show(pick(2000, 1, 2, 3), pick(2000, 4.5, 0.5), pick(100))
show(pcall(pick, 100, 1, {}, 3))
local function scale(k, ...w)   -- a constant key and the count, in a loop the C tier takes over too
  local s = 0
  for i = 1, k do s = s + w[1] * i + w.n end
  return s
end
show(scale(2000, 3, 4), scale(2000, 0.5), pcall(scale, 2000), pcall(scale, 10, "a"))
