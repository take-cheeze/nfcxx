# Shared entry: ARGV[0] names the probe.
name = ARGV[0]
h = { a: 1, b: "x", c: nil }
out = nil
out = HashMapProbe.joined(h) if name == "joined"
out = HashMapProbe.pairs(h).map { |p| p[1] }.join("|") if name == "pairs"
out = HashMapProbe.empty_count({}).to_s if name == "empty"
out = HashMapProbe.joined({ z: 0 }) if name == "single"
out = HashMapProbe.big_keys.inspect if name == "bigkey"
$stdout.write(out.nil? ? "<nil>" : out)
0
