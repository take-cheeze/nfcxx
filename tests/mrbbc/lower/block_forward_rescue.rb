def failer
  raise 'retry'
end
def step(n)
  yield n
end
def forward(&blk)
  begin
    failer
  rescue RuntimeError
    step(5, &blk)
  end
end
forward { |n| n + 7 }
