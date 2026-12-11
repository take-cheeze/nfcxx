-- ~>>, the arithmetic right shift of LuaJIT 3.0, on 64-bit integers, and its metamethod __sar.
local vals = {0, 1, -1, 5, -5, 12345, -12345, math.maxinteger, math.mininteger, 1 << 62, -(1 << 62)}
local cnts = {0, 1, 2, 31, 32, 62, 63, 64, 65, 100, -1, -2, -63, -64, -65, -100, math.mininteger, math.maxinteger}
local h = 0
for r = 1, 3 do
  for i = 1, #vals do
    for j = 1, #cnts do
      local x, y = vals[i], cnts[j]
      local v = x ~>> y
      h = (h * 31 + v) & 0xffffffffffff
    end
  end
end
print(h)
local acc = 0
for i = -200000, 200000 do acc = acc ~ (i ~>> (i % 70 - 5)) end
print(acc)
print(-8 ~>> 1, 8 ~>> -1, (-1) ~>> 200, math.mininteger ~>> 63, 1 ~>> math.mininteger, 3.0 ~>> 1)
print(pcall(function() return 1.5 ~>> 1 end))
print(pcall(function() return {} ~>> 1 end))
print(setmetatable({}, {__sar = function(a, b) return "sar" end}) ~>> 2)
