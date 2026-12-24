# frozen_string_literal: false

# What an error is about: NameError#name and receiver, NoMethodError#args, KeyError#key, also from a program's own subclass, and the
# runtime's error classes reopened
class NameError
  def missing
    r = begin; self.receiver; rescue ArgumentError; :none; end
    [r, name]
  end
end
module Mx; class Kk; end; end
begin; Nope; rescue NameError => e; p e.missing, e.receiver, e.name; end
begin; Mx::Nope; rescue NameError => e; p e.missing, e.message; end
begin; Object.const_get("Zork"); rescue NameError => e; p e.missing; end
begin; Mx.const_get(:Zork); rescue NameError => e; p e.missing; end
begin; raise NameError.new("x"); rescue NameError => e; p e.missing; end
begin; raise NameError, "abc"; rescue NameError => e; p e.missing, e.message; end
begin; raise NameError.new("x", :y, receiver: 3); rescue NameError => e; p e.missing; end
class Kq; def go = bar; def hh = self.bar2(1); def bar3 = 1; def kk(x) = x.bar3; end
k = Kq.new
begin; k.kk(3); rescue NoMethodError => e; p e.receiver, e.name; end
begin; k.kk(nil); rescue NoMethodError => e; p e.receiver, e.name; end
e = NoMethodError.new("m", :q, [1, 2]); p e.args, e.name, e.message
class Sub < NameError; def initialize(m, n) = super("sub #{m}", n); end
e = Sub.new(1, :nn); p e.name, e.message, e.class
begin; e.receiver; rescue ArgumentError => x; p x.message; end
p e.instance_variables
def key_of(e) = [e.key, e.receiver]
begin; {a: 1}.fetch(:b); rescue KeyError => e; p key_of(e); end
p key_of(KeyError.new("x", receiver: 1, key: 2))
begin; KeyError.new("x").key; rescue ArgumentError => x; p x.message; end
begin; ENV.fetch("NO_SUCH_VAR"); rescue KeyError => e; p e.key; end

e = KeyError.new("x", receiver: 1, key: 2)
p e.cause, e.message
p e.receiver
p e.key

class StandardError; def zed = [:z, message]; end
class IOError < StandardError; def yy = 2; end
class StopIteration; def ww = 3; end
begin; raise ArgumentError, "q"; rescue => e; p e.zed; end
p IOError.new("a").yy, StopIteration.new.ww, IOError.superclass, StopIteration.superclass
begin; raise StopIteration, "x"; rescue StopIteration => e; p e.ww, e.zed; end
begin; Integer("x"); rescue ArgumentError => e; p e.zed; end
class LoadError; def qq = 1; end
p LoadError.new("x").qq
