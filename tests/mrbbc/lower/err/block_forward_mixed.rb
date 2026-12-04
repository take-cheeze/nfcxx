def step
  yield 1
end
def forward(flag, &blk)
  value = if flag
            blk
          else
            nil
          end
  step(&value)
end
forward(false) { 2 }
