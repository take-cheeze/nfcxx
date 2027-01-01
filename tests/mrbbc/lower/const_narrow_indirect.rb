# CONST_NARROW: the ways to const_set that no literal const_set spells (a Method, an alias, a Symbol's to_proc, a computed send)
# are refused by the runtime, so none changes a constant behind a static read.
X = 1
module M
  def self.get = X
end
class K
  class << self
    alias_method :put, :const_set
  end
end
n = ["const", "set"].join("_").to_sym
def try
  yield
  "ran"
rescue NotImplementedError
  "refused"
end
[M.get,
 try { M.method(:const_set).call(:X, 2) },
 try { M.method(n).call(:X, 2) },
 try { Module.instance_method(:const_set).bind(M).call(:X, 2) },
 try { K.put(:X, 2) },
 try { :const_set.to_proc.call(M, :X, 2) },
 try { M.__send__(n, :X, 2) },
 try { args = [n, :X, 2]; M.__send__(*args) },
 M.get]
