# Proc#call with splat args and &block
def forward_proc(fn, *args, &block)
  fn.call(*args, &block)
end

def capture(&blk)
  blk
end

fn = ->(a, b, &blk) { blk.call(a + b) }
pr = capture { |a, b, &blk| blk ? blk.call(a * b) : a * b }

r = [forward_proc(fn, 10, 20) { |s| s * 2 }, forward_proc(pr, 3, 4) { |s| s + 1 }, forward_proc(pr, 3, 4), fn.call(1, 2) { |s| s + 10 }]
r
