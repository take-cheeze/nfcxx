# Kernel#eval of a String raises NotImplementedError when it runs: a closed world has no eval
def gen(src)
  eval(src)
end
gen("1 + 1")
