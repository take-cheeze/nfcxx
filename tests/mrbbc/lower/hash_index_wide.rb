# A hash's index holds k + 1 in 16 bits up to 65535 keys and in 32 after: it is rebuilt wide when the hash grows past that,
# and looked up, extended and cleared of a key on either side of it.
h = {}
i = 0
while i < 70_000
  h[i * 3] = i
  i += 1
end
a = [h[0], h[3], h[65_534 * 3], h[65_535 * 3], h[65_536 * 3], h[69_999 * 3], h[1], h.size]
h.delete(65_535 * 3)
h[1] = :one
[a, h[65_535 * 3], h[65_536 * 3], h[1], h.size, h.key?(209_997)]
