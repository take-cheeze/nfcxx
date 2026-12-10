# A::B reads go through the constant cache (mrbbc_getmcnst): one site, read again after the class reassigns the constant,
# defines a nested class, includes a module and makes the constant private, sees each change; another class at the same
# site (Sub, through its superclass) has its own entry. The .want is CRuby's run (the pinned mruby has no private_constant).
module M
  Z = :m
end

class Foo
  X = 1
end

class Sub < Foo
end

def read_x(c)
  c::X
rescue NameError => e
  e.message
end

def read_z(c)
  c::Z
rescue NameError => e
  e.message
end

def read_bar(c)
  c::Bar.name
rescue NameError => e
  e.message
end

def reads = [read_x(Foo), read_x(Sub), read_z(Foo), read_bar(Foo)]

r = [reads, reads]
class Foo
  X = 2
  include M
  class Bar
  end
end
r << reads
class Foo
  private_constant :X
end
r << reads << reads
r
