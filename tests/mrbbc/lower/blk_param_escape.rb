# A method returns its block parameter, which is then called: the block reads its creator's local.
def f(&b)
  b
end

f { 1 }.call
