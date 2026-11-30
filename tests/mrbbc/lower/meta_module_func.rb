module MetaModfunc
  def m(n)
    n + 1
  end
  module_function :m
end
MetaModfunc.m(41)
