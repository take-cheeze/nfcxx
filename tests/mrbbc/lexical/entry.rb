# Shared entry: ARGV[0] names the probe. An uncaught NameError ends the program with status 1.
name = ARGV[0]
out = nil
out = Outer::Inner.read_level if name == "level"
out = Outer::Inner.read_outer_only if name == "outer_only"
out = Outer::Inner.read_top if name == "top"
out = Outer::Inner.read_missing if name == "missing"
$stdout.write(out.nil? ? "<nil>" : out)
0
