# A method's block parameter kept past its home's call and called later: the block's return has no frame to take it
# (LocalJumpError).
def keep(&b)
  b
end

def mk
  keep { return 1 }
end

pr = mk
pr.call
