def forward(*args, &blk)
  n = args.size
  delegate(*args, &blk)
end
def delegate(a, b)
  yield a + b
end
forward(3, 4) { |n| n * 2 }
