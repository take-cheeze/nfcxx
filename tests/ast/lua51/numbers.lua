-- Numbers are floats that print without ".0" (State::lua51).
print(100 / 2, 7 / 2, 1e15, 1e14, 2 ^ 53, 1e100, -0.5, 10 / 3)
print("amsp 0," .. 100 / 2 .. "," .. 3 * 1.5, #"abc" / 3)
print(tostring(3.0), tostring(1e3), 0x10, 5 % 0 ~= 5 % 0, 1 / 0, -1 / 0)
print(9007199254740993, 9223372036854775807 + 1, 1000000007 * 1000000007 * 1000000007)
print(math.floor(7 / 2), math.ceil(3.2), math.floor(-3.5), math.abs(-4), math.fmod(7, 3), math.modf(3.7))
print("10" + 1, "0x10" * 2, 10 .. 20, -"2", tonumber("12") / 5, tonumber("  7  "), tonumber("ff", 16), tonumber("x"))
print(string.format("%d %d %5.2f %s %s %x", 3.7, 100 / 2, 1 / 3, 6 / 2, 1.25, 255.9))
print(string.rep("ab", 2.9), string.char(65.0, 66), ("hello"):sub(2.0, 3.0), ("hello"):sub(4 / 2))
for i = 1, 3 do io_i = (io_i or "") .. i .. ";" end
for i = 10, 1, -4 do io_i = io_i .. i .. ";" end
for i = 0, 1, 0.25 do io_i = io_i .. i .. ";" end
print(io_i)
local t = {}
t[1] = "a" t[4 / 2] = "b" t[3.0] = "c" t[2.5] = "half"
print(#t, t[2], t[6 / 2], t[5 / 2], table.concat(t, ","), table.concat({1, 2.5, 4 / 2}, "-"))
print(math.max(1, 2.5), math.min(3, 2), math.pow(2, 10), math.mod(7, 4), math.log10(1000), math.sqrt(16))
print(math.ldexp(1, 4), math.frexp(8), math.deg(math.pi), math.rad(180) == math.pi, math.atan2(0, 1), math.cosh(0))
print(1 == 1.0, 3 < 3.5, "1" == 1, 5 - 5 == 0, 2 ^ 0.5 == math.sqrt(2))
local n = 0
for i = 1, 20000 do n = n + i % 7 * 2 - i / 4 end
print(n, n .. "")
print((("x"):gsub("x", 4 / 2)), (("a1"):gsub("%d", function(d) return d * 2 end)), (("a"):gsub("a", { a = 6 / 3 })))
-- kernels the native tiers take over
local function kernel(a, b) local s = 0 for i = a, b do s = s + i / 2 if s > 1e6 then s = s % 7 end end return s end
local function fact(k) if k < 2 then return 1 end return k * fact(k - 1) end
for i = 1, 3 do kernel(1, 50) fact(5) end
print(kernel(1, 4), kernel(1, 100000), fact(5), fact(25), kernel(1, 3) .. "")
