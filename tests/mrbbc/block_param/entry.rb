# Shared entry: ARGV[0] names the probe, ARGV[1] the block it is given: inc (|x| x + 1), pair (|a, b| a + b), or none.
name = ARGV[0]
sel = ARGV[1]
out = nil
if sel == "inc"
  out = Bp.one { |x| x + 1 } if name == "one"
  out = Bp.nested { |x| x + 1 } if name == "nested"
  out = Bp.rescued { |x| x + 1 } if name == "rescued"
end
if sel == "pair"
  out = Bp.pair { |a, b| a + b } if name == "pair"
end
if sel == "none"
  out = Bp.one if name == "one"
  out = Bp.rescued if name == "rescued"
end
$stdout.write(out.to_s)
0
