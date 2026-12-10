-- State::bind_globals (NFCAST_BIND=1): `g.f` with `g` a global table is the value it has when the chunk is loaded, and a missing
-- field is a load error. tests/ast/run.sh runs this with NFCAST_BIND=1 only.
local function dist(x, y) if x > math.huge then return 0.0 end return math.sqrt(x * x + y * y) * math.pi end
local function l1(a, b) return math.abs(a) + math.abs(b) end
local s, t = 0.0, 0
for i = -3000, 3000 do s = s + dist(i, i + 1) t = t + l1(i, -i) end
print(s, t, l1(math.mininteger, 0), l1(-2.5, 1), dist(3, 4))
print(string.format("%5.2f", math.pi), string.rep("ab", 3), table.concat({1, 2}, "+"))
print(load("return math.maxx(1, 2)"))
print(load("return string.lenn"))
print(type(load("math.maxx = 1 return math.maxx")))
print(type(load("return nosuchlib and nosuchlib.f")))
print(type(load("function math.twice(x) return 2 * x end return math.twice(4)")))
local g = load("return function(a, b) return math.max(a, b) end")()
local old = math.max
math.max = function() return "replaced" end
print(g(1, 2), math.max(1, 2))
math.max = old
M = {}
function M.hello() return "hi" end
print(M.hello())
print(load("return M.hello(), M.missing"))
