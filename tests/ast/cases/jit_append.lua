-- Loops that grow tables (docs/notes/ast.md, "Allocation and safe points"): appends one past the end, appends at #t + 1, stores that
-- wait in the hash part and move over, elements of every kind copied onto the end, tables that shrink, and a callee that makes
-- garbage while the loop appends. The machine-code tier makes these stores through the interpreter's own routine.
local function fill(n)
  local a, b, c = {}, {}, {}
  for i = 1, n do a[i] = i % 97 end
  for i = 1, n do b[#b + 1] = i * 0.5 end
  local k = 0
  for i = 1, n do
    if i % 3 ~= 0 then k = k + 1 c[k] = i % 2 == 0 end
  end
  local s, w, t = 0, 0.0, 0
  for i = 1, n do s = s + a[i] w = w + b[i] end
  for i = 1, k do if c[i] then t = t + 1 end end
  return s, w, t, #a, #b, #c
end
print(fill(10))
print(fill(1000))
print(fill(70000))

local function whiles(n)
  local t = {}
  while #t < n do t[#t + 1] = #t * 2 end
  local u, i = {}, 0
  repeat
    i = i + 1
    for j = 1, 3 do u[#u + 1] = i * j end
    local k = 0
    while k < 2 do k = k + 1 u[#u + 1] = k + 0.5 end
  until i >= n
  local s = 0.0
  for j = 1, #u do s = s + u[j] end
  return #t, t[n], #u, s
end
print(whiles(7))
print(whiles(500))

local function ahead(n)            -- keys stored ahead of the array part, then the gaps are filled
  local t, s = {}, 0
  for i = 1, n do t[i * 2] = i end
  for i = 1, 2 * n, 2 do t[i] = -i end
  for i = 1, 2 * n do s = s + t[i] end
  local z = {}
  for i = -3, 3 do z[i] = i * i end
  return s, #t, t[1], t[2], t[2 * n], z[-3], z[0], z[3]
end
print(ahead(5))
print(ahead(3000))

local function shrink(n)
  local t, s = {}, 0
  for i = 1, n do t[i] = i end
  for i = 1, n // 2 do t[#t] = nil s = s + #t end
  return s, #t, t[#t], t[#t + 1]
end
print(shrink(10))
print(shrink(2000))

local function copy(rounds)
  local src = {"a", {7}, true, false, 2.5, "a long string that is not interned, to be sure of it", 3}
  local dst = {}
  for r = 1, rounds do
    for i = 1, 7 do dst[#dst + 1] = src[i] end
  end
  return #dst, dst[1], dst[2][1], dst[3], dst[4], dst[5], #dst[6], dst[7 * rounds], dst[7 * rounds - 5][1]
end
print(copy(1))
print(copy(400))

local function mk(i) local x = {i, {i + 1}, tostring(i)} return x[2][1] end
local function garbage(n)          -- the callee allocates on every iteration, so collections run while the loop appends
  local t = {}
  for i = 1, n do
    local v = mk(i)
    t[#t + 1] = v
  end
  local s = 0
  for i = 1, #t do s = s + t[i] end
  return s, #t
end
print(garbage(5))
print(garbage(60000))

local function guarded(n)          -- a store that a metatable refuses: the error leaves the loop with what was stored before
  local t = {}
  local log = setmetatable({}, {__newindex = function(_, k, v) if k > n then error("full at " .. k) end rawset(t, k, v) end})
  local ok, e = pcall(function()
    local l = log
    for i = 1, 2 * n do l[i] = i end
  end)
  return ok, e, #t
end
print(guarded(4))
print(guarded(900))

local function lens(n)             -- a length read into a local, and the length of a table with __len
  local t, s = {}, 0
  local m = setmetatable({}, {__len = function() return 41 end})
  for i = 1, n do
    t[#t + 1] = i
    local k = #t
    s = s + k * 2 + #m
  end
  return s, #t
end
print(lens(3))
print(lens(5000))
