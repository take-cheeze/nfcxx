-- LuaJIT 3.0: a compound assignment calls the metamethod with a third argument, true, so it may update its left operand in place;
-- named varargs `...name`, read without building their table when only `name[k]` and `name.n` are used.
local V = {}
V.__index = V
local function vec(x, y) return setmetatable({x = x, y = y}, V) end
V.__add = function(a, b, inplace)
  if inplace then a.x = a.x + b.x a.y = a.y + b.y return a end
  return vec(a.x + b.x, a.y + b.y)
end
V.__sub = function(a, b, inplace) return inplace and "sub in place" or "sub" end
V.__concat = function(a, b, inplace) return (inplace and "in place: " or "new: ") .. type(a) .. " .. " .. type(b) end
V.__sar = function(a, b, inplace) return inplace end
local p = vec(1, 2)
local q = p
p += vec(10, 20)
print(p == q, p.x, p.y)
local r = p + vec(1, 1)
print(r == p, r.x, r.y)
local t = {v = vec(0, 0)}
for i = 1, 3 do t.v += vec(i, i) end
print(t.v.x, t.v.y)
local d = vec(0, 0) d -= 1 print(d, vec(0, 0) - 1)
local s = vec(0, 0) s ..= "x" .. "y" print(s)
local u = "a" u ..= vec(0, 0) print(u)
print(vec(0, 0) .. "z")
local w = vec(0, 0) w ~>>= 1 print(w)
local n = 5 n += 1.5 print(n)

local function sum(...args)
  local s = 0
  for i = 1, args.n do s = s + (args[i] or 0) end
  return s, args.n, args[0], args[1.0], args["n"], args.x, args[args.n + 1]
end
print(sum(1, 2, nil, 4))
print(sum())
local function keep(...a) return a end
local kt = keep(1, nil, 3) print(kt.n, kt[1], kt[2], kt[3])
local function cap(...a) return function() return a[2] end end
print(cap(5, 6)())
local function store(...a) a[1] = 9 return a[1] end
print(store(1))
local function nested(...a) return a[1].x end
print(pcall(nested, nil))
print(nested({x = 3}))
local function cmp(...a) a[1] += 1 return a[1] end
print(cmp(4))
local function sn(...a) return a?.n end
print(sn(7))
local f = |...v| -> v[2]
print(f(1, 2, 3))
local function k(...a) local x = 1 return a[x + 1], a[#"ab"], select("#", ...) end
print(k("p", "q"))
collectgarbage("stop")
local m0 = collectgarbage("count")
local acc = 0
for i = 1, 5000 do acc = acc + sum(i, 1) end
local m1 = collectgarbage("count")
for i = 1, 5000 do acc = acc + #keep(i, 1) end
collectgarbage("restart")
print(acc, m1 - m0 < 16)  -- sum's table is never built (keep's is: it is returned)

-- the chunk name of a line directive: '@' and '=' are dropped, a name that starts with a space is a string chunk
print(pcall(load("# 10 \"file.lua\"\nerror('x')")))
print(pcall(load("# 10 \"=name\"\nerror('x')")))
print(pcall(load("# 10 \" text\"\nerror('x')")))
print(pcall(load("#10\"f\\111o\"\nerror('x')")))
