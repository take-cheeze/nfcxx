def forward(&blk)
  n = [1].size
  step(n, &blk)
end
def step(n)
  yield n
end
forward
