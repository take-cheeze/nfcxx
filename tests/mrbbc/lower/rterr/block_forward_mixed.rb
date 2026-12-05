# A local that holds the block parameter on one path and nil on the other, passed on with &: the nil path's yield has no
# block (LocalJumpError).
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
