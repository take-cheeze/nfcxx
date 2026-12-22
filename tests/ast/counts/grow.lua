-- Known bytes per line of what grows, scans and re-reads (tests/ast/counts/lines.py, docs/notes/ast.md, "Counts per line"):
-- a table value is 16 bytes, a hash node 32. Run with NFCAST_FFI=1.
local a = {}
for i = 1, 9 do a[i] = i end
local h = {}
h.a = 1 h.b = 2 h.c = 3 h.d = 4 h.e = 5 h.f = 6 h.g = 7
local c = {}
c[2] = 2
c[3] = 3
c[1] = 1
local t = {1, 2, 3, 4}
t[2] = nil
t[3] = nil
for k, v in pairs(t) do end
for k, v in pairs(h) do end
local k1, v1 = next(t, 1)
for k, v in next, t do
  local x = v
end
local s
for w in string.gmatch("ab cd", "%a+") do
  s = w
end
local f = string.find("aaaa", "a*b")
local g = string.match("xyz", "^abc")
local br = string.match("abab", "(ab)%1")
local bal = string.match("(x(y))z", "%b()")
local fr = string.find("ab", "%f[%a]b")
local sub = string.gsub("aaa b", "b", "cc")
local none = string.gsub("xyz", "^a", "")
ffi.cdef("size_t strlen(const char *s); char *strchr(const char *s, int c);")
local len = ffi.C.strlen("hello")
local tail = ffi.C.strchr("hello", 108)
local str = ffi.string(ffi.buffer("abc"))
print(a[9], h.g, c[3], k1, v1, s, f, g, br, bal, fr, sub, none, len, tail, str)
