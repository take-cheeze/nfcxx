-- LuaJIT's bit library (32-bit operations) and table.new / table.clear.
local vals = {0, 1, -1, 2^31, 2^32, 2^32 + 5, -2^31, 0x7fffffff, 1.5, 2.5, -1.5, 3.7, 1e10, -1e10, 2^52, 0xdeadbeef, "12", " 0x10 "}
for _, v in ipairs(vals) do
  io_out = (io_out or "") .. bit.tobit(v) .. " " .. bit.tohex(v) .. " " .. bit.bnot(v) .. " " .. bit.bswap(v) .. "\n"
end
print(io_out)
print(bit.band(0xff, 0x0f, 0x3), bit.bor(1, 2, 4, 8), bit.bxor(0xff, 0x0f), bit.band(-1))
for _, c in ipairs({0, 1, 4, 31, 32, 33, -1, -31}) do
  print(c, bit.lshift(1, c), bit.rshift(-256, c), bit.arshift(-256, c), bit.rol(0x12345678, c), bit.ror(0x12345678, c))
end
print(bit.tohex(255, 2), bit.tohex(255, -4), bit.tohex(-1, 16), bit.tohex(1, 0), bit.tohex(0x1234, 3))
print(pcall(bit.band, {}), pcall(bit.tobit))
local t = table.new(10, 4)
t[1] = 1 t.x = 2 setmetatable(t, {__index = function() return "mt" end})
table.clear(t)
print(#t, t.x, rawget(t, "x"), next(t))
t[1] = 5 print(t[1])
