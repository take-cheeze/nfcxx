-- A count run in which the C tier takes part (NFCAST_COUNT_LINES and NFCAST_TIER_COUNT=1, tests/ast/counts/tier.py, docs/notes/ast.md,
-- "Counts per line"): every line reads and writes the bytes it does with no tier. A global read is 16 bytes, and so is a table value.
K, Z, HALF = 3, 0, 0.5
function add(x) return x + K end                        -- called from compiled code, and inlined by the interpreter
local function poly(x)
  return add(x) * K                                     -- the function and the value: 32 a call
end
local s = 0
for i = 1, 1000 do
  s = s + K                                             -- a loop taken over: 16 an iteration
  if i % 2 == 0 and K > 2 then s = s + 1 end            -- a read that runs every other time
end
local i = 0
while i < K * 100 do i = i + 1 end                      -- the condition runs once more than the body
repeat i = i - 1; if K and i % 7 == 0 then s = s + (i > 200 ? K : 1) end until i <= Z
for i = 1, 100 do s = s + poly(i) end                   -- a compiled function that calls another
function down(n) if n <= Z then return n end return down(n - 1) end
function even(n) if n == 0 then return K end return odd(n - 1) end
function odd(n) if n == 0 then return Z end return even(n - 1) end
for i = 1, 20 do s = s + down(100) + even(100) end      -- tail calls: a jump to itself, jumps between two functions
local function div(n, d)
  for i = 1, n do s = s + K end                         -- 16 an iteration, once, though the runs that fail are made twice
  return K // d
end
for i = 1, 40 do div(10, 1) end
print(pcall(div, 10, 0))                                -- the compiled run is abandoned at the division and redone
local function bits(n, x)
  for i = 1, n do
    if i == 200 then x = x + HALF end
    x = (x | 1) + K                                     -- fails at 200: the loop is abandoned there and goes on where it was taken over
  end
end
print(pcall(bits, 300, 0))
local t = {}
for i = 1, 100 do t[i] = down(i) end                    -- the array grows 4, 8 .. 128 in an interpreted loop that calls compiled code
local function find(n)
  for i = 1, 1000 do
    if i * K > n then return i end                      -- a return from inside a loop that is taken over
  end
end
print(find(1500), find(30))
local o = {v = 1}
function o:get(n) return self.v + n end
for i = 1, 100 do s = s + o:get(i) end                  -- a method, inlined by the interpreter: 16 for looking it up, 16 for v
print(s, i, #t)
