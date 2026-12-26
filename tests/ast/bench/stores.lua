-- Loops that store into tables (docs/notes/ast.md, "Table stores in the C tier"): a fill, an update in place, a histogram, a
-- prefix sum and a sieve, in functions that take the tables as arguments and in loops of the main chunk.
local N = 200000
local function fill(t, n)            -- an append at every key the first time, a store in place after it
  for i = 1, n do t[i] = i % 97 end
end
local function scale(t, n, x)        -- an update in place
  for i = 1, n do t[i] = t[i] * x end
end
local function hist(h, t, n, m)      -- a key that is computed from an element
  for i = 1, n do
    local k = t[i] % m + 1
    h[k] = h[k] + 1
  end
end
local function prefix(p, t, n)       -- an element read back after it was stored
  p[1] = t[1]
  for i = 2, n do p[i] = p[i - 1] + t[i] end
end
local function sieve(s, n)           -- nested loops, stores only
  for i = 1, n do s[i] = 1 end
  local c = 0
  for i = 2, n do
    if s[i] == 1 then
      c = c + 1
      for j = i + i, n, i do s[j] = 0 end
    end
  end
  return c
end

local a, f, p, h, s = {}, {}, {}, {}, {}
for k = 1, 16 do h[k] = 0 end
local primes = 0
for r = 1, 20 do
  fill(a, N)
  fill(f, N)
  scale(f, N, 1.5)
  scale(f, N, 2)
  hist(h, a, N, 16)
  prefix(p, a, N)
  primes = primes + sieve(s, N)
end
print(a[N], f[N], p[N], h[1], h[16], primes)

local m, total = {}, 0               -- the same in the main chunk
for i = 1, N do m[i] = i end
for r = 1, 20 do
  for i = 1, N do m[i] = m[i] + r end
  for i = N, 2, -1 do m[i - 1] = m[i - 1] + m[i] % 3 end
  total = total + m[1]
end
print(total, m[N])
