-- Loops that are hot in library functions kept in locals (`local floor = math.floor`): a kernel that the tier compiles as a function,
-- and loops of the main chunk that only on-stack replacement or the JIT can take over (docs/notes/ast.md, "Native calls").
local floor, ceil, min, max, sin, cos, fmod, exp, log = math.floor, math.ceil, math.min, math.max, math.sin, math.cos, math.fmod, math.exp, math.log

local function quant(n)   -- floor, min, max on a float: the usual clamp
  local s = 0
  for i = 1, n do
    local x = i * 0.37
    s = s + min(max(floor(x) % 17, 3), 11) + ceil(x * 0.5) % 3
  end
  return s
end
print(quant(6000000))

local function wave(n)    -- sin, cos, exp, log, fmod: floats all the way
  local s = 0.0
  for i = 1, n do
    local x = i * 0.001
    s = s + sin(x) * cos(x * 2) + fmod(x, 0.75) + log(exp(x * 0.0001) + 1.0)
  end
  return s
end
print(string.format("%.6f", wave(2000000)))

local a, b = 0, 0.0       -- the same in loops of the main chunk
for i = 1, 6000000 do
  a = a + min(i % 13, 7) + max(i % 5, 2)
end
for i = 1, 6000000 do
  b = b + floor(i * 0.25)
end
print(a, b)
