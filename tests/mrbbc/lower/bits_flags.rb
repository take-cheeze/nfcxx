FLAG_A = 1
FLAG_B = 4
def has?(v, f)
  v.allbits?(f)
end
def clear?(v, f)
  v.nobits?(f)
end
[has?(5, FLAG_A), has?(5, FLAG_B), has?(5, 2), clear?(5, 2), clear?(5, FLAG_B), 0.anybits?(FLAG_A) ? 1 : 0]
