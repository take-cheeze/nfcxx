# 2^30 bits at the most (mruby's bigint limit), counting the receiver's 32-bit limbs
x = 1 << 40
x << 1073741761
