# Shared entry: ARGV[0] names the probe, ARGV[1] selects the source value (a 4 items, b 1, c empty, d nil, e 5, f 2 items).
name = ARGV[0]
sel = ARGV[1]
x = nil
x = [1, 2, 3, 4] if sel == "a"
x = [1] if sel == "b"
x = [] if sel == "c"
x = 5 if sel == "e"
x = [1, 2] if sel == "f"
out = nil
out = Pst.split_tail(x) if name == "split_tail"
out = Pst.split_pre(x) if name == "split_pre"
$stdout.write(out.inspect)
0
