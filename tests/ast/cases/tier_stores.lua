-- Table stores made by compiled code (docs/notes/ast.md, "Table stores in the C tier"): stores into the array part in place, appends
-- and keys of the hash part through the engine, and what an abandoned run leaves: the stores it made are undone and the interpreter
-- makes them again, so a loop that stores and then fails leaves exactly what the interpreter alone leaves.
local function show(...)
  local t = table.pack(...)
  for i = 1, t.n do
    local v = t[i]
    if math.type(v) == "float" then t[i] = string.format("%.14g", v) else t[i] = tostring(v) end
  end
  print(table.concat(t, " "))
end
-- the elements 1..n of t, with their kinds, and the border when the table has no hole
local function dump(t, n)
  local parts = {}
  for i = 1, n do
    local v = t[i]
    parts[#parts + 1] = math.type(v) == "float" and string.format("%.14g", v) or tostring(v)
  end
  return table.concat(parts, ",")
end
local function sum(t, n) local s = 0 for i = 1, n do s = s + t[i] end return s end

-- ---- kernels that store: a fill, an update in place, a histogram, a prefix sum, a copy ----
local function fill(t, n) for i = 1, n do t[i] = i end end
local function ffill(t, n, x) for i = 1, n do t[i] = i * x end end
local function double(t, n) for i = 1, n do t[i] = t[i] * 2 end end
local function hist(h, n, m) for i = 1, n do local k = i * 7 % m + 1 h[k] = h[k] + 1 end end
local function prefix(t, n) for i = 2, n do t[i] = t[i] + t[i - 1] end end
local function copy(a, b, n) for i = 1, n do b[i] = a[i] end end
local function mixfill(t, n) for i = 1, n do if i % 3 == 0 then t[i] = i / 2 else t[i] = i end end end
local function set1(t, k, v) t[k] = v end
local function swap(t, i, j) local x = t[i] t[i] = t[j] t[j] = x end
local function reverse(t, n) local i, j = 1, n while i < j do swap(t, i, j) i = i + 1 j = j - 1 end end

local N = 700
for r = 1, 3 do
  local a, b, h = {}, {}, {}
  fill(a, N)
  show(sum(a, N), a[1], a[N], #a)
  double(a, N)
  double(a, N)
  show(sum(a, N), a[1], a[N], #a)
  ffill(b, N, 0.5)
  show(sum(b, N), b[1], b[N], #b)
  ffill(b, N, 3)           -- integers over floats
  double(b, N)
  show(sum(b, N), math.type(b[1]), b[N])
  for k = 1, 11 do h[k] = 0 end
  hist(h, 5000, 11)
  show(dump(h, 11))
  prefix(a, N)
  show(a[1], a[2], a[N])
  copy(a, b, N)
  show(sum(b, N) == sum(a, N), b[N])
  mixfill(a, N)
  show(dump(a, 9), sum(a, N))
  reverse(a, N)
  show(dump(a, 6), a[N])
  set1(a, 1, 1.5) set1(a, 2, 7) set1(a, N + 1, 9) set1(a, N + 3, 11) set1(a, 0, 13) set1(a, -5, 15)
  show(a[1], a[2], a[N + 1], a[N + 2], a[N + 3], a[0], a[-5], #a)
end

-- ---- appends, keys of the hash part, holes ----
local function append(t, n) local c = 0 for i = 1, n do c = c + 1 t[c] = i * 2 end return c end
local function sparse(t, n) for i = 1, n do t[i * 1000] = i end end
local function backwards(t, n) for i = n, 1, -1 do t[i] = i end end   -- the hash part first, then the array part takes them
local function evens(t, n) for i = 2, n, 2 do t[i] = i end end
local function odds(t, n) for i = 1, n, 2 do t[i] = i end end
for r = 1, 3 do
  local t = {}
  show(append(t, 1000), #t, t[1], t[1000], t[1001])
  show(append(t, 1500), #t, t[1001], t[1500])
  local s = {}
  sparse(s, 300)
  show(s[1000], s[300000], s[1], s[999], sum(s, 0))
  sparse(s, 300)
  local bk = {}
  backwards(bk, 500)
  show(#bk, sum(bk, 500))
  local eo = {}
  evens(eo, 400)
  show(eo[1], eo[2], eo[400])
  odds(eo, 400)
  show(#eo, sum(eo, 400))
  local holes = {1, nil, 3, nil, nil, 6}
  fill(holes, 6)
  show(dump(holes, 7))
end

-- ---- the same table twice, and a callee that stores into the table its caller stores into ----
local function shift(a, b, n) for i = 2, n do a[i] = b[i - 1] + 1 end end
local function inner(t, i) t[i + 1] = t[i] + 10 return t[i] end
local function outer(t, n) for i = 1, n do t[i] = inner(t, i) * 2 end end
local up = {}
local function viaup(n) for i = 1, n do up[i] = i * i end end
gstore = {}
local function viaglobal(n) for i = 1, n do gstore[i] = i + 0.5 end end
for r = 1, 3 do
  local t = {}
  fill(t, 50)
  shift(t, t, 50)
  show(dump(t, 8), t[50])
  local u = {1}
  outer(u, 40)
  show(dump(u, 8), u[41])
  viaup(60)
  viaglobal(60)
  show(sum(up, 60), sum(gstore, 60))
end

-- ---- the key and the value are evaluated before the store, the key first ----
local cnt = 0
local function bump() cnt = cnt + 1 return cnt * 100 end
local function order(t, n) for i = 1, n do t[cnt + 1] = bump() end end
for r = 1, 3 do
  local t = {}
  cnt = 0
  order(t, 20)
  show(dump(t, 5), t[20], t[21], cnt)
end

-- ---- what compiled code leaves to the interpreter: metatables, values that are not numbers, keys that are not integers ----
local log = {}
local function proxy()
  return setmetatable({}, {__newindex = function(t, k, v) log[#log + 1] = k rawset(t, k, v * 2) end})
end
for r = 1, 3 do
  log = {}
  local p = proxy()
  fill(p, 5)
  fill(p, 5)                 -- the keys are there now: raw stores
  show(dump(p, 5), #log, log[1], log[5])
  local q = setmetatable({1, 2, 3}, {__index = function(t, k) return k end, __newindex = function(t, k, v) rawset(t, k, -v) end})
  double(q, 6)
  show(dump(q, 6))
  local ro = setmetatable({}, {__newindex = function() error("read only") end})
  show(pcall(fill, ro, 3))
  local st = {"a", "b", "c", 4}
  fill(st, 3)                -- numbers over strings
  show(dump(st, 4))
  show(pcall(double, {1, 2, "x", 4}, 4))
  set1(st, "k", 1) set1(st, 2.0, 22) set1(st, 2.5, 25) set1(st, 1, nil) set1(st, 3, true) set1(st, 4, "s")
  show(st.k, st[2], st[2.5], st[1], st[3], st[4])
  show(pcall(set1, st, nil, 1), pcall(set1, st, 0 / 0, 1), pcall(set1, 5, 1, 1), pcall(set1, nil, 1, 1), pcall(set1, "s", 1, 1))
end

-- ---- a run that stores and then fails: what was stored stays, as the interpreter leaves it ----
local function fail_div(t, n, d) for i = 1, n do t[i] = t[i] + 100 // (d - i) end end      -- an integer division by zero at i == d
local function fail_hole(t, n) for i = 1, n do t[i] = t[i + 1] * 2 end end                  -- a nil at the end
local function fail_mid(t, n) for i = 1, n do t[i] = i t[i + 1] = t[i + 2] + 1 end end    -- a store, then a failing read, in one iteration
local function fail_call(t, n, d) for i = 1, n do t[i] = set1(t, i + 1, i) or 100 % (d - i) end end
for r = 1, 3 do
  local t = {}
  fill(t, 30)
  show(pcall(fail_div, t, 30, 12))
  show(dump(t, 14))
  show(pcall(fail_div, t, 30, 0))
  show(dump(t, 3), t[30])
  local u = {}
  fill(u, 20)
  show(pcall(fail_hole, u, 20))
  show(dump(u, 21))
  local w = {1, 2, 3, 4}
  show(pcall(fail_mid, w, 9))
  show(dump(w, 6))
  local x = {}
  fill(x, 10)
  show(pcall(fail_call, x, 10, 6))
  show(dump(x, 10))
  local strs = {"p", "q", "r", "s", "t"}     -- the strings that were overwritten come back, and are overwritten again
  show(pcall(fail_div, strs, 5, 3))
  show(dump(strs, 5))
  local grown = {}                           -- appends that are undone and made again
  show(pcall(function(t, n) local c = 0 for i = 1, n do c = c + 1 t[c] = i t[c] = t[c] + 100 // (40 - i) end end, grown, 60))
  show(#grown, grown[1], grown[39], grown[40], grown[41])
end

-- ---- long loops: more stores than a checkpoint keeps, then a failure; the loop goes on in the interpreter from the checkpoint ----
local total = 0
local function long_for(t, n, d)
  local s = 0
  for i = 1, n do
    t[i] = i
    s = s + t[i]
    total = total + 1
    t[i] = t[i] + 1000 // (d - i)
  end
  return s
end
local function long_while(t, n, d)
  local i, s = 0, 0.0
  while i < n do
    i = i + 1
    t[i] = i * 0.5
    s = s + 100 % (d - i)
    total = total + 2
  end
  return s
end
local function long_repeat(t, n, d)
  local i, s = 0, 0
  repeat
    i = i + 1
    t[i] = (t[i] or 0) + i
    s = s + 7 // (d - i)
    total = total + 3
  until i >= n
  return s
end
local function long_float(t, n, d)
  local c = 0
  for x = 1.0, n, 0.5 do
    c = c + 1
    t[c] = x
    total = total + (1 // (d - c))
  end
  return c
end
local function long_ret(t, n, d)
  for i = 1, n do
    t[i] = i
    if i == d then return i * 2 end
  end
  return -1
end
for r = 1, 3 do
  local t = {}
  total = 0
  show(pcall(long_for, t, 5000, 3333))
  show(#t, t[1], t[3332], t[3333], t[3334], total)
  show(pcall(long_for, t, 5000, 6000))
  show(#t, t[1], t[5000], total)
  local u = {}
  total = 0
  show(pcall(long_while, u, 4000, 2777))
  show(#u, u[2776], u[2777], u[2778], total)
  local v = {}
  for i = 1, 3000 do v[i] = 1 end
  total = 0
  show(pcall(long_repeat, v, 3000, 2100))
  show(v[1], v[2099], v[2100], v[2101], total)
  local w = {}
  total = 0
  show(pcall(long_float, w, 2000, 1800))
  show(#w, w[1], w[1799], w[1800], w[1801], total)
  local z = {}
  show(long_ret(z, 4000, 2500), #z, long_ret(z, 100, 0), #z)
end

-- ---- loops of the main chunk, with their locals; a function that stores more than the undo log holds ----
do
  local a, h, n, acc = {}, {0, 0, 0, 0, 0}, 0, 0.0
  for i = 1, 3000 do a[i] = i % 17 end
  for i = 1, 3000 do local k = a[i] % 5 + 1 h[k] = h[k] + 1 end
  local i = 0
  while i < 3000 do i = i + 1 a[i] = a[i] * 2 + 0.5 n = n + 1 end
  repeat i = i - 1 acc = acc + a[i + 1] a[i + 1] = 0 until i == 0
  show(dump(h, 5), n, acc, sum(a, 3000), #a)
  local ok, err = pcall(function()
    local b = {}
    for i = 1, 2000 do b[i] = i b[i] = b[i] // (1500 - i) end
  end)
  show(ok, err)
  local big = {}
  fill(big, 400000)
  fill(big, 400000)
  show(#big, big[1], big[400000], sum(big, 1000))
end

-- ---- `#t`: appends at #t + 1, a stack that shrank before, a run that is undone, a __len ----
local function push(t, n) for i = 1, n do t[#t + 1] = i * 3 end return #t end
local function pushfail(t, n, d) for i = 1, n do t[#t + 1] = 100 // (d - i) end return #t end
local function pairup(a, b, n) for i = 1, n do a[#a + 1] = #b b[#b + 1] = #a end return #a + #b end
local function lenof(t) return #t end
for r = 1, 3 do
  local t = {}
  show(push(t, 100), t[1], t[100], t[101])
  for i = 1, 60 do t[#t] = nil end        -- nils at the end of the array part: the border is searched for
  show(lenof(t), push(t, 30), t[40], t[41], t[70], t[71])
  for i = #t, 1, -1 do t[i] = nil end
  show(lenof(t), push(t, 5), dump(t, 6))
  local u = {}
  show(pcall(pushfail, u, 50, 20))
  show(#u, u[1], u[19], u[20])
  show(pcall(pushfail, u, 5, 3))
  show(#u, u[20], u[21], u[22])
  local a, b = {}, {}
  show(pairup(a, b, 40), a[1], a[40], b[1], b[40])
  local c = {}
  show(pairup(c, c, 20), dump(c, 8), #c)
  local m = setmetatable({1, 2}, {__len = function() return 7 end})
  show(lenof(m), pcall(push, m, 2), m[3], m[8], m[9])
  show(lenof("abc"), pcall(lenof, 5), lenof({}))
  local s, n = {}, 0
  for i = 1, 2000 do s[#s + 1] = i % 7 if #s % 2 == 0 then n = n + #s end end
  show(#s, n, sum(s, #s))
end
