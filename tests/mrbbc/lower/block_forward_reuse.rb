class Callable
  def call
    20
  end
end
def step(n)
  yield n
end
def forward(n = 3, &blk)
  prefix = Callable.new.call
  prefix + step(n, &blk)
end
[forward { |n| n * 2 }, forward(5) { |n| n + 1 }]
