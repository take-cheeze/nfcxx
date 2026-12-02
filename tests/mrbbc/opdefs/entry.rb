# Shared entry: ARGV[0] names the probe, ARGV[1] selects the receiver: a is 7, anything else -3. The result is written.
name = ARGV[0]
x = ARGV[1] == "a" ? 7 : -3
v = Vec.new(x)
out = nil
out = v[2] if name == "index"
out = (v[1] = 5; v.n) if name == "store"
out = v % 4 if name == "mod"
out = v & 6 if name == "and"
out = v | 6 if name == "or"
out = v ** 2 if name == "pow"
out = v <=> Vec.new(3) if name == "cmp"
out = -v if name == "neg"
out = +v if name == "pos"
out = ~v if name == "inv"
$stdout.write(out.to_s)
0
