-- The math library functions the tiers run as operations (docs/notes/ast.md, "Native calls"): called through locals, upvalues,
-- globals and as fields of `math`, in kernels and in loops of the main chunk, on the values where the kinds of the results matter.
local floor, ceil, min, max, fmod, abs, sqrt = math.floor, math.ceil, math.min, math.max, math.fmod, math.abs, math.sqrt
local sin, cos, tan, asin, acos, atan, exp, log = math.sin, math.cos, math.tan, math.asin, math.acos, math.atan, math.exp, math.log
local tointeger, ult, mtype = math.tointeger, math.ult, math.type
local huge, mini, maxi = math.huge, math.mininteger, math.maxinteger
local nan = huge - huge

local function show(...)
  local t = table.pack(...)
  for i = 1, t.n do
    local v = t[i]
    if v ~= v then t[i] = "nan"
    elseif mtype(v) == "float" then t[i] = string.format("%.17g", v) .. (1 / v < 0 and v == 0 and "(-0)" or "")
    else t[i] = tostring(v) end
  end
  print(table.concat(t, " "))
end

-- kernels: one function per shape, called often enough to be compiled, with integers, floats and both
local function k_floor(x) return floor(x) end
local function k_ceil(x) return ceil(x) end
local function k_fc(x) return floor(x) + ceil(x) * 2 end
local function k_min(a, b) return min(a, b) end
local function k_max(a, b) return max(a, b) end
local function k_min3(a, b, c) return min(a, b, c) end
local function k_max3(a, b, c) return max(a, b, c) end
local function k_clamp(x, lo, hi) return min(max(x, lo), hi) end
local function k_fmod(a, b) return fmod(a, b) end
local function k_abs(x) return abs(x) end
local function k_toint(x) return tointeger(x) end
local function k_ult(a, b) return ult(a, b) end
local function k_trig(x) return sin(x) + cos(x) * 2 + tan(x) * 3 end
local function k_inv(x) return asin(x) + acos(x) * 2 + atan(x) * 3 end
local function k_atan2(y, x) return atan(y, x) end
local function k_explog(x) return log(exp(x) + 1) + sqrt(x * x) end
local function k_field(x) return math.floor(x) + math.max(x, 2) + math.min(x, 3.5) end

local ints = {0, 1, -1, 7, -7, 3, mini, maxi, mini + 1, 2^53 | 0}
local flts = {0.0, -0.0, 0.5, -0.5, 1.5, -1.5, 2.0, -2.0, 1e15 + 0.5, 2^53, 2^62, 2^63, -2^63, -2^63 - 2048, 1e300, -1e300, huge, -huge, nan}

for round = 1, 3 do
  for _, x in ipairs(ints) do show("i", x, k_floor(x), k_ceil(x), k_fc(x), k_abs(x), k_toint(x)) end
  for _, x in ipairs(flts) do
    show("f", x, k_floor(x), k_ceil(x), k_abs(x), k_toint(x))
    show("fc", pcall(k_fc, x))
  end
  for _, a in ipairs(ints) do
    for _, b in ipairs(ints) do
      show("ii", a, b, k_min(a, b), k_max(a, b), k_ult(a, b), pcall(k_fmod, a, b))
    end
  end
  for _, a in ipairs(flts) do
    for _, b in ipairs(flts) do show("ff", a, b, k_min(a, b), k_max(a, b), k_fmod(a, b), k_atan2(a, b)) end
    for _, b in ipairs(ints) do show("fi", a, b, k_min(a, b), k_max(b, a), k_min(b, a), k_max(a, b), k_fmod(a, b), k_fmod(b, a)) end
  end
  show(k_min3(3, 1, 2), k_min3(3.0, 1, 2), k_min3(1, 1.0, 2), k_min3(1.0, 1, 2), k_max3(3, 3.0, 2), k_max3(3.0, 3, 2), k_max3(nan, 1.0, 2.0), k_min3(1.0, nan, 0.5))
  show(k_clamp(5, 1, 3), k_clamp(-5, 1, 3), k_clamp(2.5, 1, 3), k_clamp(0.0, -0.0, 0.0), k_clamp(-0.0, 0.0, 0.0), k_clamp(nan, 1.0, 3.0))
  for _, x in ipairs({0.0, 0.25, -0.75, 1.0, 3, -2, 1e-300, 0.1 + 0.2}) do show("t", x, k_trig(x), k_atan2(x, 2), k_atan2(2, x), k_explog(x)) end
  for _, x in ipairs({0.0, 0.25, -0.75, 1.0, 1, -1, 1.5, nan}) do show("v", x, k_inv(x)) end
  for _, x in ipairs({1, 2.5, 3, -7.25, 2^40 + 0.5}) do show("fl", x, k_field(x)) end
end

-- errors and the values that leave the compiled code
print(pcall(k_fmod, 1, 0))
print(pcall(k_fmod, mini, -1), pcall(k_fmod, 7, -1))
print(pcall(k_floor, "x"), pcall(k_min, 1, "y"), pcall(k_toint, "8"), k_toint(3.5), k_toint(2^63))
print(k_floor("3.7"), k_ceil("3.2"), k_max(10, 9))

-- loops of the main chunk: integers and floats through the same functions
local si, sf, sm = 0, 0.0, 0
for i = 1, 3000 do
  local x = i * 0.37 - 400
  si = si + floor(x) - ceil(x * 0.5) + min(i % 13, 7) * max(i % 5, 2)
  sf = sf + min(x, 100.5) + max(x, -100.25) + fmod(x, 7.5) + abs(x)
  sm = sm + fmod(i * 7, i % 11 + 1) + tointeger(i * 2.0)
end
show(si, sf, sm)

local st = 0.0
for i = 1, 2000 do
  local x = i * 0.01
  st = st + sin(x) * cos(x) + exp(-x) + log(x) + atan(x) + atan(x, 3) + sqrt(x)
end
show(st)

-- a float that floor cannot make an integer of, in the middle of a loop: the result is a float from there on
local acc, last = 0, 0
for i = 1, 400 do
  local v = floor(i < 200 and i * 1.5 or i * 1e17)
  acc = acc + (v % 1000)
  last = v
end
show(acc, last)
local n1, n2 = 0, 0
for i = 1, 400 do   -- only now and then, and no outer local changes its kind: the code is left and entered again
  local x = i * 1.5
  if i % 3 == 0 then x = x * 1e18 end
  local v = floor(x) + ceil(x)
  if v % 2 == 0 then n1 = n1 + 1 else n2 = n2 + 1 end
end
show(n1, n2)
local c1, c2 = 0, 0
for i = 1, 300 do
  local q = tointeger(i / 2)
  if q then c1 = c1 + q else c2 = c2 + 1 end
end
show(c1, c2)

-- the fields of math, read at every call
local sg = 0
for i = 1, 3000 do
  sg = sg + math.floor(i / 3) + math.max(i % 7, 3) - math.min(i % 5, 2) + math.abs(i - 1500)
end
show(sg)

-- a function that is replaced: the code made for the old one must not run
local calls = 0
local function myfloor(x) calls = calls + 1 return x * 2 end
local function swap(n, f)
  local fl = f
  local s = 0
  for i = 1, n do s = s + fl(i + 0.5) end
  return s
end
show(swap(500, floor), swap(500, myfloor), swap(500, floor), swap(500, ceil), calls)
gfl = math.floor
local function viaglobal(n) local s = 0 for i = 1, n do s = s + gfl(i * 0.75) end return s end
show(viaglobal(500))
gfl = math.ceil
show(viaglobal(500))
gfl = function(x) return 1 end
show(viaglobal(500))
local saved = math.floor
local function viafield(n) local s = 0 for i = 1, n do s = s + math.floor(i * 0.75) end return s end
show(viafield(500), viafield(500))
math.floor = math.ceil
show(viafield(500))
math.floor = function(x) return 2 end
show(viafield(500))
math.floor = saved
show(viafield(500))
local realmath = math
math = {floor = function(x) return 3 end}
show(viafield(500))
math = realmath
show(viafield(500))

-- min and max of values that are not numbers: `<` decides, as in Lua 5.4 (the tiers leave these to the interpreter)
print(pcall(math.min, true), pcall(math.min, 1, true), pcall(math.max, nil, 1))
print(pcall(math.min, "a", "b"), pcall(math.max, "a", "b"), pcall(math.min, "10", 9))
local lt = setmetatable({}, {__lt = function(a, b) return true end})
print(math.min(lt, 1) == 1, math.max(1, lt) == lt, pcall(k_min, 1, {}), pcall(k_max, "x", "y"), pcall(k_min3, 1, 2, false))
print(select("#", math.min(1, 2, 3)), math.type(math.min(1, 1.0)), math.type(math.max(1, 1.0)), math.type(math.max(1.0, 1)))
