-- The LuaJIT 3.0 syntax (docs/notes/luajit.md): ?: ?. ?? ! && || != ~>> compound assignment, continue, const, short functions, # lines.
-- ternary
local function sign(x) return x < 0 ? -1 : x > 0 ? 1 : 0 end
print(sign(-5), sign(0), sign(7))
print(true ? false : 1, nil ? 1 : 2, (1 > 2) ? "a" : "b")
local o = {m = function(self) return "m" end}
print(1 ? (o:m()) : 2)
-- customary operators
print(!nil, !1, 1 != 2, 1 != 1, true && 3, false || 4, nil && 1)
-- coalescing
local u = {greeting = false}
print(u.greeting ?? "hi", u.missing ?? "dflt", nil ?? nil ?? 3)
local calls = 0
local function side() calls = calls + 1 return 9 end
print(1 ?? side(), calls)
-- safe navigation
local t = {a = {b = {c = 42}}, f = function(x) return x, x + 1 end, obj = o}
print(t?.a?.b?.c, t?.x?.b?.c, t.a?.["b"]?.c)
local n = nil
print(n?.x, n?.[1], n?.(1), n?.:m())
print(t.f?.(5))
print(t.obj?.:m(), t.obj:m?.(), t.obj:zz?.())
print(select('#', t.f?.(1)), select('#', n?.f()))
n?.x = 5
t.a?.y = 7
print(t.a.y)
-- compound assignment
local x = 10
x += 5 x -= 3 x *= 2 print(x)
x = 7; x %= 4; print(x)
local s = "a"; s ..= "b" .. "c"; print(s)
local bits = 12; bits &= 10; print(bits); bits |= 1; print(bits); bits ~= 3; print(bits)
bits = 1; bits <<= 4; print(bits); bits >>= 2; print(bits)
local cnt = 0
local tt = {5, 6}
local function idx() cnt = cnt + 1 return 2 end
tt[idx()] += 10
print(tt[2], cnt)
local deep = {p = {q = 1}}
local function get() cnt = cnt + 1 return deep end
get().p.q += 1
print(deep.p.q, cnt)
g_glob = 1; g_glob += 41; print(g_glob)
local function up() x += 1 return x end
print(up(), x)
-- continue
local out = {}
for i = 1, 10 do
  if i % 2 == 0 then continue end
  if i > 7 then break end
  out[#out + 1] = i
end
print(table.concat(out, ","))
local i, w = 0, {}
while i < 6 do
  i = i + 1
  if i == 3 then continue end
  w[#w + 1] = i
end
print(table.concat(w, ","))
local r, j = {}, 0
repeat
  j = j + 1
  if j == 2 then continue end
  r[#r + 1] = j
until j >= 4
print(table.concat(r, ","))
for k, v in ipairs({1, 2, 3, 4}) do
  if v == 2 then continue; end
  r[#r + 1] = v * 10
end
print(table.concat(r, ","))
local continue = 5; print(continue)
-- const
const LIMIT = 100
const function twice(v) return v * 2 end
print(LIMIT, twice(4))
print(load("const a = 1; a = 2"))
print(load("const a = 1; do local a = 3 end"))
local const = 3; print(const)
-- short functions
local add = |a, b| -> a + b
local inc = x -> x + 1
local k = || -> 42
local blk = |...| -> do local s = 0 for _, v in ipairs({...}) do s = s + v end return s end
print(add(2, 3), inc(9), k(), blk(1, 2, 3))
local function map(f, l) local r = {} for i2 = 1, #l do r[i2] = f(l[i2]) end return r end
print(table.concat(map(v -> v * v, {1, 2, 3}), " "))
-- underscores, empty statements
print(1_000_000, 0x_ff, 0xF_F);;;
-- arithmetic shift
print(-16 ~>> 2, 16 ~>> 2, -1 ~>> 1)
-- line directive
print(type(load("x = 1\n# 100 \"other.lua\"\nerror('here')")))
print(pcall(load("x = 1\n# 100 \"other.lua\"\nerror('here')")))
print(load("repeat if x then continue end local z = 1 until z"))
print(load("continue"))
print(load("local a = 1; a != 2"))
local m1, m2 = t.f?.(3)
print(m1, m2)
local q1, q2
q1, q2 = t.f?.(4)
print(q1, q2)
print(#{t.f?.(1)})
local function rr() return t.f?.(8) end
print(rr())
for v1, v2 in t.f?.(1) ~= nil and function(_, c) if c < 3 then return c + 1, c end end or nil, nil, 0 do r[#r+1] = v1 end print(table.concat(r, ";"))
local z1, z2, z3 = n?.f()
print(z1, z2, z3)
