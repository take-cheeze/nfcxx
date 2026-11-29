def source(x)
  x + 1
end
alias saved source
alias chain saved
def source(x)
  x * 10
end
[saved(2), chain(3), source(4)]
