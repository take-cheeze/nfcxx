# The second guess of a versioned loop (mrb_lower.cpp's ver_regions, ver_version): a loop whose first guard asks for small
# integers gets a second guard and copy that ask for a Float where the first guessed a small integer with no evidence.
# The arguments come from an Array, so no entry specialized by argument types takes the call. Each case gives the guards
# values of other kinds, or a sum that turns into a Float, a Bignum or an error part way.

def sum_to(n, step)
  s = 0
  i = 0
  while i < n
    s += i * step
    i += 1
  end
  s
end

def scaled(n, f, g)
  acc = 0.0
  i = 0
  while i < n
    acc = acc + f * i - g
    i += 1
  end
  acc
end

def try_sum(n, step)
  sum_to(n, step)
rescue => e
  e.class
end

args = [10, 3, 0.5, -0.25, 2**62, 2**70, 1.0 / 0.0, nil, "x", 7, 2**40]
r = []
r << sum_to(args[0], args[1])
r << sum_to(args[0], args[2])
r << sum_to(args[0], args[3])
r << sum_to(args[0], args[4])
r << sum_to(args[0], args[5])
r << sum_to(args[0], args[6])
r << sum_to(args[2] * 20, args[2])
r << sum_to(args[0], args[0] - args[9])
r << try_sum(args[0], args[7])
r << try_sum(args[0], args[8])
r << try_sum(args[7], args[2])
r << sum_to(0, args[2])
r << scaled(args[0], args[2], args[3])
r << scaled(args[0], args[1], args[9])
r << scaled(args[0], args[2], args[1])
r << scaled(args[0], args[6], args[2]).infinite?
r << scaled(args[0], args[10], args[1])
[3, 0.5].each do |st|
  r << sum_to(args[0], st)
end
r
