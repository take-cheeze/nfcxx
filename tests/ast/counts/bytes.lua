-- Known bytes per line (tests/ast/counts/lines.py, docs/notes/ast.md, "Counts per line"): a table value is 16 bytes.
local a = {}
for i = 1, 100 do a[i] = 101 - i end
local s = 0
for i = 1, 100 do s = s + a[i] end
for _, v in ipairs(a) do s = s + v end
table.sort(a)
local text = string.rep("x", 1000)
local up = string.upper(text)
local twice = text .. up
table.insert(a, 1, 0)
local joined = table.concat({"ab", "cd", "ef"})
local at = string.find(twice, "XX", 1, true)
print(s, a[1], #twice, joined, at)
