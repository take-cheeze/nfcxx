# Shared entry: ARGV[0] names the probe. The result is written.
name = ARGV[0]
v = Vis.new
out = nil
out = v.try_hid if name == "hid"
out = v.try_secret if name == "secret"
out = v.try_public if name == "public"
$stdout.write(out.to_s)
0
