-- continue and ?: in hot loops, which the C tier and the JIT compile (docs/notes/luajit.md, "The tiers").
local c = 0
for i = 1, 3000000 do
  if i % 3 == 0 then continue end
  c += i % 5
end
print(c)
local w, i = 0, 0
while i < 1000000 do
  i += 1
  if i % 4 == 1 then continue end
  w += 1
end
print(w)
local r, j = 0, 0
repeat
  j += 1
  if j % 2 == 0 then continue end
  r += j
until j >= 1000000
print(r)
for x = 1.0, 100000.0 do
  if x % 2 == 0 then continue end
  r -= 1
end
print(r)
local s = 0
for a = 1, 300 do
  for b = 1, 300 do
    if (a + b) % 7 == 0 then continue end
    s += 1
  end
  if a % 2 == 0 then continue end
  s += 1000
end
print(s)
local function clamp(x, lo, hi) return x < lo ? lo : x > hi ? hi : x end
local s = 0
for i = -1000, 300000 do s += clamp(i % 1000, 100, 900) end
print(s)
local f = 0.0
for i = 1, 200000 do f += i % 3 == 0 ? 0.5 : 1.5 end
print(f)
local mx = 0
for i = 1, 200000 do mx = (i * 7919) % 100003 > mx ? (i * 7919) % 100003 : mx end
print(mx)
local m = 0
for i = 1, 100000 do m = m + (i % 2 == 0 ? i : -i) end
print(m)
local mixed = 0
for i = 1, 1000 do mixed = i % 2 == 0 ? mixed + 1 : mixed + 0.5 end
print(mixed)
local tb = {}
for i = 1, 100 do tb[i] = i % 3 == 0 end
local cnt = 0
for i = 1, 100 do cnt += tb[i] ? 1 : 0 end
print(cnt)
local function fib(n) return n < 2 ? n : fib(n - 1) + fib(n - 2) end
print(fib(25))
