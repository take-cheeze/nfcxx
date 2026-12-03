# A class body makes a block that escapes the body through a method's block parameter, and is called later.
def f(&b)
  b
end

class K
  X = f { 3 }
end

K::X.call
