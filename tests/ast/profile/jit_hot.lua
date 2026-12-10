-- A hot loop for the sampling profiler of the JIT's loops (tests/ast/run.sh; docs/notes/ast.md, "JIT profile"): a few tenths of a
-- second in the machine code, so that its report has samples in the loop (the loop is named by its line, 4, in any case).
local s = 0
for i = 1, 200000000 do
  s = s + i * 3
  if s > 1000000 then s = s - 999999 end
end
print(s)
