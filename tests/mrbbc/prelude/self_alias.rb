# alias_method :x, :x of a builtin defines nothing, also in a file that never runs (bootsnap's Kernel#require)
# allow-core-redef
p require("set") || true
def patch
  Object.const_get(:Kernel).module_eval do
  end
end
if ENV["NEVER_SET"]
  module Kernel
    alias_method :require_plain, :require
    alias_method :require, :require
    def require(path) = [:mine, require_plain(path)]
    private :require
  end
end
p require("set")
class K
  def go = require("set")
end
p K.new.go
class Selfs
  alias_method :puts, :puts
  alias_method :to_s, :to_s
  alias inspect inspect
  def size = 3
  alias_method :size, :size
end
class Subs < Selfs
  alias_method :size, :size
end
class Selfs
  def size = 4
end
s = Subs.new
p s.size, Selfs.new.size, s.to_s.start_with?("#<Subs"), s.inspect.start_with?("#<Subs")
class << s
  alias_method :hash, :hash
  alias to_s to_s
end
p s.hash == s.hash, s.to_s.start_with?("#<Subs")
