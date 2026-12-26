-- Loops that are hot in the LuaJIT 3.0 syntax the tiers did not lower (docs/notes/luajit.md, "The tiers"): `??`, a compound
-- assignment to a computed key (a hidden slot holds the key), and reads of a named vararg.
local function clamp(n, lo)   -- `??` on numbers: the left value is never nil
  local s = 0
  for i = 1, n do
    local x = i % 11
    s = s + (x ?? lo) + (lo ?? 1)
  end
  return s
end
print(clamp(8000000, 3))

local hist = {}
for i = 1, 16 do hist[i] = 0 end
for i = 1, 6000000 do         -- the key is computed once, into a hidden slot
  hist[i % 16 + 1] += i % 3
end
local t = 0
for i = 1, 16 do t = t + hist[i] * i end
print(t)

local function sum(n, ...args)   -- `args[k]` and `args.n` read the frame's varargs; no table is built
  local s = 0
  for i = 1, n do
    if args[i % args.n + 1] > 2 then s = s + 1 end
  end
  return s
end
print(sum(6000000, 1, 5, 2, 7, 3))
