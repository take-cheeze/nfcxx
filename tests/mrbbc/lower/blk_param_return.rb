# A method returns its block parameter: the block escapes its call and still runs, reading the local of its creator.
def f(&b)
  b
end

def mk(a)
  c = a * 2
  f { c + 1 }
end

mk(5).call
