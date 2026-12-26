-- `x - 0` with an integer constant zero: Lua's compiler codes it as `x + 0` (OP_ADDI), so -0.0 gives 0.0 there, and -0.0 with a
-- zero that is a variable or a float constant. A string and a metamethod still see a subtraction.
local x = -0.0
local z = 0
local zc <const> = 0
print(x - 0, x + 0, x - 0.0, 0 - x, x - z, x - zc, x - (0), x - (1 - 1), x - -0, x - 0x0)
print(-0.0 - 0, 0.0 - 0, x - 1 + 1, (x - 0) - 0, -(x - 0), 1 / (x - 0), 1 / (x - z))
local t = {-0.0, 0.0, 5, 2.5}
for i = 1, #t do print(t[i] - 0, t[i] - z, math.type(t[i] - 0)) end
print("-0.0" - 0, "-0.0" + 0, "-0" - 0, "0x10" - 0, "5" - 0, math.type("5" - 0))
local mt = {__sub = function(a, b) return "sub:" .. tostring(b) end, __add = function(a, b) return "add:" .. tostring(b) end}
local o = setmetatable({}, mt)
print(o - 0, o + 0, o - z, o - 0.0)
print(pcall(function() return nil - 0 end))
print(pcall(function() local q = {} return q.f - 0 end))
print(pcall(function() return "a" - 0 end))
print(pcall(function() return {} - 0 end))
-- hot loops, so that the tiers take them
local function f(v, n) local s = 0.0 for i = 1, n do s = v - 0 end return s end
print(f(-0.0, 200000), f(0.0, 200000), f(-1.5, 200000), 1 / f(-0.0, 200000))
local function g(v, n) local s = 0.0 for i = 1, n do s = v - z end return s end
print(g(-0.0, 200000), 1 / g(-0.0, 200000))
local function h(n) local s, c = -0.0, 0 for i = 1, n do s = s - 0; c = c - 0 end return s, c end
print(h(200000))
local function k(a, n) for i = 1, n do a[1] = a[2] - 0 end return a[1] end
print(k({1.0, -0.0}, 200000), k({1, 7}, 200000))
local a <const>, b <const> = 0, 0
print(x - a, x - b)
local function up() return x - zc, x - b, x - a end
print(up())
local c <const> = 0.0
local d <const> = 1 - 1
print(x - c, x - d)
