# attr_* of names known at run time in a `class << self` body (mail's Unicode tables), and a module_eval of a String there
# (excon's request methods: it is only compiled here, as a closed world has no eval).
class A
  X = %i[aa bb]
  class << self
    attr_reader(*X)
    attr_writer(*X)
  end
  @aa = 1
end
module M
  Y = %i[cc]
  class << self
    attr_accessor(*Y)
  end
end
A.bb = 2
M.cc = 3
class Lazy
  class << self
    [].each { |m| module_eval "def #{m} = 1" }
  end
end
result = [A.aa, A.bb, M.cc, A.respond_to?(:aa), A.new.respond_to?(:aa)]
result
