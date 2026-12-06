# a break in the body of proc { } (CRuby's LocalJumpError when the proc is called) is not lowered yet
pr = proc { |x| break x }
pr.call(1)
