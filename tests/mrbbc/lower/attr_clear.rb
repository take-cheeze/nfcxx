# ATTR_CLEAR: an ATTR_SITE's code does not test the method epoch; the runtime takes a taught cell's class away when the epoch
# moves. Here the cells are taught, cleared and taught again: by a method defined, removed and defined again (one site each
# side of the change, and both cleared by one change), by a constant set, and by classes that are made, read and collected,
# so that a new class may stand where a cell's old one did. (attr_site.rb reads one site through the other changes.)
S = Struct.new(:v, :w)

class K
  attr_reader :v

  def initialize(v)
    @v = v
  end
end

def read(o) = o.v
def read_w(o) = o.w

def pass(s, k)
  [read(s), read_w(s), read(k), read_w(s)]
end

s = S.new(1, 2)
k = K.new(3)
r = []
3.times { r << pass(s, k) }

class K
  def extra = :extra
end
r << pass(s, k)
r << pass(s, k)
k.define_singleton_method(:v) { :single }
r << read(k)
r << read(K.new(4))
r << read(K.new(5))
Later = 1
r << pass(s, K.new(6))
r << pass(s, K.new(7))

# classes read once each and dropped, with their objects
sum = 0
i = 0
while i < 60
  c = Struct.new(:v)
  o = c.new(i)
  sum += read(o) + read(o)
  sum += read(c.new(1))
  GC.start if i % 13 == 0
  i += 1
end
r << sum
r << read(c.new(:after))
r << pass(s, k)
# a site no cell has taught: an object with no variables and the main object are no one's class (a cell with none holds 1)
def read_v(o) = o.v
def name_of
  yield
rescue NoMethodError
  :none
end
r << name_of { read_v(Object.new) }
r << name_of { read_v(self) }
r << read_v(k)
r
