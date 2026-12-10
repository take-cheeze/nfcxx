-- the JIT's loops in the profile (tests/ast/run.sh, docs/notes/profiler.md, "nfcast JIT"): with --jit and NFCAST_TIER_PROFILE=1, each
-- run of a loop's machine code is one enter/exit pair at the loop's site, named "nfcast_jit:jit.lua:<line>:<kind>". The loops are in
-- the main chunk, which the C tier does not compile (it is vararg), so they are the JIT's
local t = 0
for k = 1, 5 do
  local s = 0
  for i = 1, 100000 do s = s + i end
  t = t + s
end
local n = 0
while n < 100000 do n = n + 1 end
print(t, n)
