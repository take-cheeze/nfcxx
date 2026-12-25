-- The library functions called as fields (`math.floor(x)`), which the tiers compile only when the fields are bound at load
-- (NFCAST_BIND=1, docs/notes/luajit.md "Early binding of library fields"); without it this program is interpreted.
local function quant(n)
  local s = 0
  for i = 1, n do
    local x = i * 0.37
    s = s + math.min(math.max(math.floor(x) % 17, 3), 11) + math.ceil(x * 0.5) % 3
  end
  return s
end
print(quant(6000000))

local function wave(n)
  local s = 0.0
  for i = 1, n do
    local x = i * 0.001
    s = s + math.sin(x) * math.cos(x * 2) + math.fmod(x, 0.75) + math.log(math.exp(x * 0.0001) + 1.0)
  end
  return s
end
print(string.format("%.6f", wave(2000000)))

local a, b = 0, 0.0
for i = 1, 6000000 do
  a = a + math.min(i % 13, 7) + math.max(i % 5, 2)
end
for i = 1, 6000000 do
  b = b + math.floor(i * 0.25)
end
print(a, b)
